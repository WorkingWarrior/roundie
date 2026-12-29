#!/usr/bin/env python3
"""Exclusive ownership of one physical board on this host.

Tools open the serial port exclusively (pyserial and esptool use flock on
the tty), but that lock lives only as long as one open file. It does not
cover a sequence of steps (OTA, restart, tests), the gap while the board
re-enumerates after a reset, or OpenOCD, which reaches the board through
libusb and never opens the tty. This module adds a lock per physical board:

  * The key is the board's /dev/serial/by-id name, which carries the USB
    serial number (for the ESP32-S3 USB Serial/JTAG unit, its MAC), so it
    does not change with the ttyACM number.
  * The lock is flock(2) on LOCK_DIR/<key>.lock. The kernel releases it when
    the last descriptor closes, so a killed or crashed owner never leaves a
    stale lock. The file also records who holds it, for diagnostics only.
  * A process that holds a lock adds the key to ROUNDIE_HW_LOCK_HELD (keys
    separated by "/", which no file name contains), so its
    child tools on the same board do not ask for it again.

The lock is advisory: a program that neither calls this module nor flocks
the same file (a bare `cat /dev/ttyACM0`, an IDE monitor) is not stopped
by it. Other projects on this host take part by flocking the same file:

  flock -n /tmp/hw-locks/<by-id name>.lock <command>

Usage:
  python3 tools/hw_lock.py status [--port PORT]
  python3 tools/hw_lock.py run --port PORT [--owner LABEL] -- COMMAND ...
  python3 tools/hw_lock.py check --port PORT

`run` takes the lock and replaces itself with COMMAND, which then holds the
lock for its lifetime (also when started in the background, such as the
serial hub). `check` exits 0 when this process tree holds the lock.
"""

import argparse
import errno
import fcntl
import json
import os
import socket
import sys
import time
from pathlib import Path

LOCK_DIR = Path(os.environ.get("ROUNDIE_HW_LOCK_DIR", "/tmp/hw-locks"))
BY_ID_DIR = Path("/dev/serial/by-id")
HELD_ENV = "ROUNDIE_HW_LOCK_HELD"

_held = {}  # key -> descriptor, kept open for the life of this process


class BoardBusy(RuntimeError):
    pass


def board_key(port, by_id_dir=BY_ID_DIR):
    """The by-id name of the board behind PORT, or None for a pty or a hub link.

    A by-id path gives its own name, even while the board is away
    (re-enumerating). A /dev/ttyACM* path is matched to its by-id entry.
    """
    path = Path(port)
    if path.parent == by_id_dir:
        return path.name
    try:
        target = path.resolve(strict=True)
    except OSError:
        return None
    if not by_id_dir.is_dir():
        return None
    for entry in sorted(by_id_dir.iterdir()):
        try:
            if entry.resolve(strict=True) == target:
                return entry.name
        except OSError:
            continue
    return None


def lock_path(key, lock_dir=None):
    return (lock_dir or LOCK_DIR) / f"{key}.lock"


def held_keys():
    return [key for key in os.environ.get(HELD_ENV, "").split("/") if key]


def ancestors(pid=None):
    """This process and its parents, including PID 1: in a container it is an
    ordinary process (the test runner, for one) that can hold a lock."""
    chain = []
    pid = pid or os.getpid()
    while pid > 0 and pid not in chain:
        chain.append(pid)
        try:
            stat = Path(f"/proc/{pid}/stat").read_text()
        except OSError:
            break
        pid = int(stat[stat.rindex(")") + 2:].split()[1])
    return chain


def held_by_tree(key, lock_dir=None):
    """True when this process or one of its parents holds the lock.

    The environment alone is not trusted: the parent that set it may have
    died and someone else may hold the lock now.
    """
    if key in _held:
        return True
    if key not in held_keys() or not is_locked(key, lock_dir):
        return False
    owner = read_owner(key, lock_dir) or {}
    return owner.get("pid") in ancestors()


def read_owner(key, lock_dir=None):
    try:
        text = lock_path(key, lock_dir).read_text(encoding="utf-8")
    except OSError:
        return None
    try:
        return json.loads(text)
    except ValueError:
        return {"unparsed": text[:200]}


def is_locked(key, lock_dir=None):
    """True when some process holds the lock. Diagnostic: the answer may be stale at once."""
    path = lock_path(key, lock_dir)
    if key in _held:
        return True
    try:
        descriptor = os.open(path, os.O_RDONLY | os.O_CLOEXEC)
    except FileNotFoundError:
        return False
    try:
        fcntl.flock(descriptor, fcntl.LOCK_EX | fcntl.LOCK_NB)
    except OSError as error:
        if error.errno in (errno.EWOULDBLOCK, errno.EAGAIN):
            return True
        raise
    finally:
        os.close(descriptor)
    return False


def describe_owner(key, lock_dir=None):
    owner = read_owner(key, lock_dir)
    if not owner:
        return "owner unknown"
    parts = [f"pid {owner.get('pid')}", f"owner {owner.get('owner') or '-'}"]
    if owner.get("since"):
        parts.append(f"since {owner['since']}")
    if owner.get("command"):
        parts.append(f"command {owner['command']}")
    if owner.get("cwd"):
        parts.append(f"cwd {owner['cwd']}")
    return ", ".join(parts)


def acquire(key, owner=None, command=None, lock_dir=None):
    """Take the board lock for the rest of this process's life. Never waits."""
    if held_by_tree(key, lock_dir):
        return
    directory = lock_dir or LOCK_DIR
    directory.mkdir(mode=0o755, parents=True, exist_ok=True)
    path = lock_path(key, directory)
    descriptor = os.open(path, os.O_RDWR | os.O_CREAT | os.O_CLOEXEC, 0o644)
    try:
        fcntl.flock(descriptor, fcntl.LOCK_EX | fcntl.LOCK_NB)
    except OSError as error:
        os.close(descriptor)
        if error.errno in (errno.EWOULDBLOCK, errno.EAGAIN):
            raise BoardBusy(f"board {key} is in use: {describe_owner(key, directory)}; "
                            f"lock {path}") from None
        raise
    record = {
        "pid": os.getpid(),
        "owner": owner or os.environ.get("ROUNDIE_HW_OWNER", ""),
        "command": command or " ".join(sys.argv)[:300],
        "cwd": os.getcwd(),
        "host": socket.gethostname(),
        "since": time.strftime("%Y-%m-%dT%H:%M:%S%z"),
    }
    os.ftruncate(descriptor, 0)
    os.pwrite(descriptor, (json.dumps(record) + "\n").encode("utf-8"), 0)
    _held[key] = descriptor
    if key not in held_keys():
        os.environ[HELD_ENV] = "/".join(held_keys() + [key])


def acquire_port(port, owner=None):
    """Lock the board behind PORT; a pty or hub link needs no lock (the hub holds it)."""
    key = board_key(port)
    if key is not None:
        acquire(key, owner)
    return key


def tty_users(port):
    """(pid, command) of processes that have PORT's device node open."""
    try:
        target = Path(port).resolve(strict=True)
    except OSError:
        return []
    users = []
    for process in Path("/proc").iterdir():
        if not process.name.isdigit():
            continue
        try:
            for descriptor in (process / "fd").iterdir():
                try:
                    if Path(os.readlink(descriptor)) == target:
                        command = (process / "cmdline").read_bytes().replace(b"\0", b" ").decode(errors="replace")
                        users.append((int(process.name), command.strip()[:160]))
                        break
                except OSError:
                    continue
        except OSError:
            continue
    return users


def status(port=None):
    if port:
        ports = [Path(port)]
    elif BY_ID_DIR.is_dir():
        ports = sorted(BY_ID_DIR.iterdir())
    else:
        ports = []
    known = {board_key(p) for p in ports}
    if LOCK_DIR.is_dir():
        ports += [BY_ID_DIR / p.stem for p in sorted(LOCK_DIR.glob("*.lock")) if p.stem not in known]
    lines = []
    for path in ports:
        key = board_key(path)
        if key is None:
            lines.append(f"{path}: not a board under {BY_ID_DIR}")
            continue
        present = (BY_ID_DIR / key).exists()
        node = os.path.realpath(BY_ID_DIR / key) if present else "absent"
        state = f"LOCKED ({describe_owner(key)})" if is_locked(key) else "free"
        lines.append(f"{key}\n  node {node}\n  lock {state}")
        for pid, command in tty_users(BY_ID_DIR / key) if present else []:
            lines.append(f"  tty open by pid {pid}: {command}")
    return "\n".join(lines) if lines else f"no boards under {BY_ID_DIR}"


def main():
    parser = argparse.ArgumentParser(description=__doc__, formatter_class=argparse.RawDescriptionHelpFormatter)
    commands = parser.add_subparsers(dest="action", required=True)
    show = commands.add_parser("status", help="list boards, lock owners and processes with the tty open")
    show.add_argument("--port")
    run = commands.add_parser("run", help="take the lock, then exec COMMAND holding it")
    run.add_argument("--port", required=True)
    run.add_argument("--owner", help="who holds it (session, project); also ROUNDIE_HW_OWNER")
    run.add_argument("command", nargs=argparse.REMAINDER)
    check = commands.add_parser("check", help="exit 0 if this process tree holds the lock")
    check.add_argument("--port", required=True)
    args = parser.parse_args()

    if args.action == "status":
        print(status(args.port))
        return 0
    key = board_key(args.port)
    if key is None:
        print(f"{args.port}: not a board under {BY_ID_DIR}", file=sys.stderr)
        return 2
    if args.action == "check":
        held = held_by_tree(key)
        print(f"{key}: {'held by this process tree' if held else 'NOT held by this process tree'}; "
              f"{'LOCKED (' + describe_owner(key) + ')' if is_locked(key) else 'free'}")
        return 0 if held else 1
    command = args.command[1:] if args.command[:1] == ["--"] else args.command
    if not command:
        parser.error("run needs a COMMAND after --")
    try:
        acquire(key, args.owner, " ".join(command))
    except BoardBusy as error:
        print(f"hw_lock: {error}", file=sys.stderr)
        return 75  # EX_TEMPFAIL
    if key in _held:
        os.set_inheritable(_held[key], True)
    os.execvp(command[0], command)


if __name__ == "__main__":
    sys.exit(main())
