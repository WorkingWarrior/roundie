"""tools/roundie_serial_hub.py against a fake device on a pseudo-terminal:
the tools' own open_serial and reply reader work through the link, the log
keeps every device line with the client attached or not, and a device that
disappears and returns (restart, re-enumeration) is reopened."""

import os
from pathlib import Path
import sys
import tempfile
import threading
import time
import tty
import unittest

ROOT = Path(__file__).resolve().parents[1]
sys.path.insert(0, str(ROOT / "tools"))

import roundie_serial_hub  # noqa: E402
from roundie_time import open_serial, read_serial_reply  # noqa: E402


class FakeDevice:
    """A pty whose slave plays the device's USB port, reached through a
    symlink that can be pointed at a new pty, as by-id paths are."""

    def __init__(self, link):
        self.link = Path(link)
        self.master = None
        self.attach()

    def attach(self):
        self.master, slave = os.openpty()
        tty.setraw(slave)
        name = os.ttyname(slave)
        os.close(slave)
        if self.link.is_symlink():
            self.link.unlink()
        self.link.symlink_to(name)

    def detach(self):
        self.link.unlink()
        os.close(self.master)
        self.master = None

    def write(self, data):
        os.write(self.master, data)

    def read_line(self, timeout=5.0):
        line = bytearray()
        deadline = time.monotonic() + timeout
        os.set_blocking(self.master, False)
        while time.monotonic() < deadline:
            try:
                byte = os.read(self.master, 1)
            except BlockingIOError:
                time.sleep(0.005)
                continue
            line.extend(byte)
            if byte == b"\n":
                return bytes(line)
        raise AssertionError("no line from the hub")


class SerialHubTests(unittest.TestCase):
    def setUp(self):
        self.work = Path(tempfile.mkdtemp(prefix="roundie-hub-"))
        self.device = FakeDevice(self.work / "device")
        self.log = open(self.work / "device.log", "a+", encoding="utf-8")
        self.hub = roundie_serial_hub.Hub(str(self.work / "device"), self.work / "tty", self.log, open_serial)
        self.stop = threading.Event()
        self.thread = threading.Thread(target=self.hub.run, args=(self.stop.is_set,), daemon=True)
        self.thread.start()

    def tearDown(self):
        self.stop.set()
        self.thread.join(5)
        self.hub.close()
        self.log.close()
        if self.device.master is not None:
            self.device.detach()

    def logged(self):
        self.log.flush()
        return (self.work / "device.log").read_text(encoding="utf-8")

    def wait_logged(self, text, timeout=5.0):
        deadline = time.monotonic() + timeout
        while time.monotonic() < deadline:
            if text in self.logged():
                return
            time.sleep(0.02)
        self.fail(f"{text!r} not in the log:\n{self.logged()}")

    def test_tool_round_trip_and_log(self):
        self.wait_logged("port open")
        self.device.write(b"I (100) boot: before any client\n")
        self.wait_logged("< I (100) boot: before any client")
        with open_serial(str(self.work / "tty")) as port:
            port.write(b"!RP1 7 STATUS\n")
            self.assertEqual(self.device.read_line(), b"!RP1 7 STATUS\n")
            self.device.write(b"I (200) rep_app: DIAG x PASS\r\n!RP1 7 OK {}\n")
            reply = read_serial_reply(port, b"!RP1 7 ", time.monotonic() + 5, 1024)
            self.assertEqual(reply, b"!RP1 7 OK {}\n")
            # A second tool cannot attach while one holds the link.
            with self.assertRaises(Exception):
                open_serial(str(self.work / "tty"))
        self.wait_logged("> !RP1 7 STATUS")
        self.wait_logged("< I (200) rep_app: DIAG x PASS")
        self.wait_logged("< !RP1 7 OK {}")
        # Without a client the log still receives everything, and the next
        # client does not read what came before it attached.
        self.device.write(b"between clients\n" * 400)
        self.wait_logged("between clients")
        with open_serial(str(self.work / "tty")) as port:
            port.write(b"!RP1 8 STATUS\n")
            self.assertEqual(self.device.read_line(), b"!RP1 8 STATUS\n")
            self.device.write(b"!RP1 8 OK {}\n")
            self.assertEqual(read_serial_reply(port, b"!RP1 8 ", time.monotonic() + 5, 1024), b"!RP1 8 OK {}\n")

    def test_long_host_lines_are_truncated_in_the_log(self):
        self.wait_logged("port open")
        with open_serial(str(self.work / "tty")) as port:
            port.write(b"!RP1 9 DATA " + b"ab" * 1000 + b"\n")
            self.assertTrue(self.device.read_line().endswith(b"ab\n"))
        self.wait_logged("bytes)")
        self.assertNotIn("ab" * 200, self.logged())

    def test_device_restart_is_reopened(self):
        self.wait_logged("port open")
        self.device.write(b"panic: Guru Meditation\n")
        self.wait_logged("panic: Guru Meditation")
        self.device.detach()
        self.wait_logged("port lost")
        time.sleep(0.3)
        self.device.attach()
        deadline = time.monotonic() + 5
        while self.logged().count("port open") < 2 and time.monotonic() < deadline:
            time.sleep(0.02)
        self.assertEqual(self.logged().count("port open"), 2, self.logged())
        self.device.write(b"I (5) boot: back\n")
        self.wait_logged("I (5) boot: back")
        with open_serial(str(self.work / "tty")) as port:
            port.write(b"!RP1 10 STATUS\n")
            self.assertEqual(self.device.read_line(), b"!RP1 10 STATUS\n")


if __name__ == "__main__":
    unittest.main()
