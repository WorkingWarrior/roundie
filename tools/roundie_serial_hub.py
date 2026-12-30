#!/usr/bin/env python3
"""Shares the device's USB serial port between the log and the tools.

The firmware writes its log and the protocol replies (!RP1, !RE1, ...) to the
same USB Serial/JTAG port, and the tools open that port exclusively. While a
tool runs, nothing else can read the log, and between tool runs nobody reads
it at all. This hub owns the port and offers it to the tools as a
pseudo-terminal:

  python3 tools/roundie_serial_hub.py --port "$PORT" --link /tmp/roundie.tty \
      --log device.log &
  python3 tools/roundie_elf.py --port /tmp/roundie.tty status

Every byte from the device goes to the client attached to the link and,
line by line, to the log with host time stamps. Bytes from the client go to
the device. One client at a time: the tools open the link exclusively, as
they open the real port. After a device restart, panic or USB re-enumeration
the hub reopens the port and records the gap in the log; the link stays.

It opens the port as the tools do (DTR and RTS asserted, see
roundie_time.open_serial), so attaching it does not reset the board. It never
writes on its own: only what a client sends.
"""

import argparse
import errno
import os
import re
import select
import signal
import sys
import time
import tty
from pathlib import Path

sys.path.insert(0, str(Path(__file__).resolve().parent))

LINE_LIMIT = 4096        # a longer device line is logged in pieces
HOST_ECHO_LIMIT = 160    # host lines (upload DATA) are logged truncated
REOPEN_INTERVAL = 0.1


def redact(line):
    """Keeps Wi-Fi network names and passwords (RN1, also base64) out of the log."""
    line = re.sub(r"(!RN1 \S+ (?:ADD|REMOVE)) .*", r"\1 <redacted>", line)
    return re.sub(r'("ssids":)\[[^\]]*\]?', r"\1<redacted>", line)


class Hub:
    def __init__(self, port_path, link, log, opener):
        self.port_path = port_path
        self.link = Path(link)
        self.log = log
        self.opener = opener
        self.port = None
        self.device_line = bytearray()
        self.host_line = bytearray()
        self.started = time.monotonic()
        self.master, slave = os.openpty()
        tty.setraw(slave)
        # Held open so that the master never reads EIO between clients.
        self.slave = slave
        os.set_blocking(self.master, False)
        if self.link.is_symlink() or self.link.exists():
            self.link.unlink()
        self.link.symlink_to(os.ttyname(slave))

    def close(self):
        if self.link.is_symlink():
            self.link.unlink()
        if self.port is not None:
            self.port.close()
        os.close(self.master)
        os.close(self.slave)

    def note(self, kind, text):
        elapsed = time.monotonic() - self.started
        stamp = time.strftime("%H:%M:%S", time.localtime())
        self.log.write(f"{elapsed:11.6f} {stamp} {kind} {text}\n")
        self.log.flush()

    def open_port(self):
        try:
            self.port = self.opener(self.port_path)
        except Exception as error:  # the device is away: retry later
            self.port = None
            return str(error)
        self.port.timeout = 0
        self.note("#", f"port open {self.port_path}")
        return None

    def lost_port(self, reason):
        self.note("#", f"port lost: {reason}")
        try:
            self.port.close()
        except Exception:
            pass
        self.port = None
        self.flush_device_line()

    def flush_device_line(self):
        if self.device_line:
            self.note("<", redact(bytes(self.device_line).decode("utf-8", "replace").rstrip("\r\n")))
            self.device_line.clear()

    def from_device(self, data):
        try:
            os.write(self.master, data)
        except BlockingIOError:
            pass  # no client reading and the queue is full: the log has it
        except OSError as error:
            if error.errno not in (errno.EIO, errno.EAGAIN):
                raise
        for byte in data:
            self.device_line.append(byte)
            if byte == 0x0A or len(self.device_line) >= LINE_LIMIT:
                self.flush_device_line()

    def from_host(self, data):
        self.port.write(data)
        for byte in data:
            if byte == 0x0A:
                text = bytes(self.host_line).decode("utf-8", "replace").rstrip("\r")
                text = redact(text)
                if len(text) > HOST_ECHO_LIMIT:
                    text = text[:HOST_ECHO_LIMIT] + f"... ({len(text)} bytes)"
                self.note(">", text)
                self.host_line.clear()
            elif len(self.host_line) < 2 * HOST_ECHO_LIMIT:
                self.host_line.append(byte)

    def run(self, stop):
        last_error = None
        while not stop():
            if self.port is None:
                error = self.open_port()
                if error is not None:
                    if error != last_error:
                        self.note("#", f"waiting for {self.port_path}: {error}")
                        last_error = error
                    time.sleep(REOPEN_INTERVAL)
                    continue
                last_error = None
            try:
                readable, _, _ = select.select([self.port.fileno(), self.master], [], [], 0.2)
            except (OSError, ValueError) as error:
                self.lost_port(error)
                continue
            if self.port.fileno() in readable:
                try:
                    data = os.read(self.port.fileno(), 4096)
                except OSError as error:
                    self.lost_port(error)
                    continue
                if not data:  # readable and empty: the device went away
                    self.lost_port("end of file")
                    continue
                self.from_device(data)
            if self.master in readable:
                try:
                    data = os.read(self.master, 4096)
                except BlockingIOError:
                    data = b""
                except OSError as error:
                    if error.errno != errno.EIO:
                        raise
                    data = b""
                if data:
                    try:
                        self.from_host(data)
                    except Exception as error:
                        self.lost_port(error)


def main():
    parser = argparse.ArgumentParser(description=__doc__, formatter_class=argparse.RawDescriptionHelpFormatter)
    parser.add_argument("--port", required=True, help="the device: a stable /dev/serial/by-id path")
    parser.add_argument("--link", required=True, help="path of the symlink the tools use as --port")
    parser.add_argument("--log", required=True, help="log file, appended")
    args = parser.parse_args()
    from roundie_time import open_serial
    from hw_lock import BoardBusy, acquire_port

    # The hub owns the board for its whole life, also while the board is
    # away after a reset, so no other tool can take it in that gap.
    try:
        if acquire_port(args.port) is None:
            parser.error(f"{args.port} is not a board under /dev/serial/by-id")
    except BoardBusy as error:
        print(f"roundie_serial_hub: {error}", file=sys.stderr)
        sys.exit(75)

    stopping = []
    signal.signal(signal.SIGTERM, lambda *_: stopping.append(True))
    signal.signal(signal.SIGINT, lambda *_: stopping.append(True))
    with open(args.log, "a", encoding="utf-8") as log:
        hub = Hub(args.port, args.link, log, open_serial)
        hub.note("#", f"hub started, link {args.link}")
        try:
            hub.run(lambda: bool(stopping))
        finally:
            hub.note("#", "hub stopped")
            hub.close()


if __name__ == "__main__":
    main()
