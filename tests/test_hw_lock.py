"""Board lock: stable key, exclusion between processes, release on death, nesting."""
import os
from pathlib import Path
import subprocess
import sys
import tempfile
import time
import unittest

ROOT = Path(__file__).resolve().parents[1]
sys.path.insert(0, str(ROOT / "tools"))

import hw_lock  # noqa: E402

KEY = "usb-Espressif_USB_JTAG_serial_debug_unit_00:11:22:33:44:55-if00"


def holder_script(lock_dir, key, extra=""):
    return (f"import sys, time; sys.path.insert(0, {str(ROOT / 'tools')!r}); import hw_lock\n"
            f"from pathlib import Path\n"
            f"hw_lock.acquire({key!r}, 'test-holder', lock_dir=Path({str(lock_dir)!r}))\n"
            f"{extra}"
            f"print('held', flush=True); time.sleep(30)\n")


class HwLockTests(unittest.TestCase):
    def setUp(self):
        self.directory = tempfile.TemporaryDirectory()
        self.lock_dir = Path(self.directory.name) / "locks"
        self.children = []
        hw_lock._held.clear()
        self.saved_env = os.environ.pop(hw_lock.HELD_ENV, None)

    def tearDown(self):
        for child in self.children:
            child.kill()
            child.wait()
        for descriptor in hw_lock._held.values():
            os.close(descriptor)
        hw_lock._held.clear()
        os.environ.pop(hw_lock.HELD_ENV, None)
        if self.saved_env is not None:
            os.environ[hw_lock.HELD_ENV] = self.saved_env
        self.directory.cleanup()

    def start_holder(self, extra="", env=None):
        child = subprocess.Popen([sys.executable, "-c", holder_script(self.lock_dir, KEY, extra)],
                                 stdout=subprocess.PIPE, text=True, env=env)
        self.children.append(child)
        self.assertEqual(child.stdout.readline().strip(), "held")
        return child

    def test_key_is_the_by_id_name_whatever_the_tty_number(self):
        by_id = Path(self.directory.name) / "by-id"
        by_id.mkdir()
        node = Path(self.directory.name) / "ttyACM7"
        node.write_text("")
        (by_id / KEY).symlink_to(node)
        self.assertEqual(hw_lock.board_key(by_id / KEY, by_id), KEY)
        self.assertEqual(hw_lock.board_key(node, by_id), KEY)
        # A by-id path keeps its key while the board is away (re-enumerating).
        self.assertEqual(hw_lock.board_key(by_id / "usb-gone-if00", by_id), "usb-gone-if00")
        other = Path(self.directory.name) / "pts0"
        other.write_text("")
        self.assertIsNone(hw_lock.board_key(other, by_id))

    def test_second_process_is_refused_with_the_owner(self):
        child = self.start_holder()
        with self.assertRaises(hw_lock.BoardBusy) as caught:
            hw_lock.acquire(KEY, lock_dir=self.lock_dir)
        self.assertIn(f"pid {child.pid}", str(caught.exception))
        self.assertIn("test-holder", str(caught.exception))
        self.assertTrue(hw_lock.is_locked(KEY, self.lock_dir))

    def test_killed_owner_releases_the_lock(self):
        child = self.start_holder()
        child.kill()
        child.wait()
        hw_lock.acquire(KEY, lock_dir=self.lock_dir)
        self.assertIn(KEY, hw_lock._held)
        self.assertEqual(hw_lock.read_owner(KEY, self.lock_dir)["pid"], os.getpid())

    def test_child_of_the_owner_reuses_the_lock(self):
        hw_lock.acquire(KEY, lock_dir=self.lock_dir)
        self.assertIn(KEY, os.environ[hw_lock.HELD_ENV].split("/"))
        # The child would be refused if it took a lock of its own.
        self.start_holder()

    def test_inherited_environment_alone_does_not_grant_the_lock(self):
        child = self.start_holder()
        # A stale or copied variable: the holder is not this process's ancestor.
        os.environ[hw_lock.HELD_ENV] = KEY
        with self.assertRaises(hw_lock.BoardBusy):
            hw_lock.acquire(KEY, lock_dir=self.lock_dir)
        self.assertFalse(hw_lock.held_by_tree(KEY, self.lock_dir))
        child.kill()

    def test_run_execs_the_command_holding_the_lock(self):
        by_id_key = "usb-test-board-if00"
        env = dict(os.environ, ROUNDIE_HW_LOCK_DIR=str(self.lock_dir))
        env.pop(hw_lock.HELD_ENV, None)
        child = subprocess.Popen(
            [sys.executable, str(ROOT / "tools/hw_lock.py"), "run", "--port", f"/dev/serial/by-id/{by_id_key}",
             "--owner", "runner", "--", sys.executable, "-c",
             "import os, time; print(os.environ['ROUNDIE_HW_LOCK_HELD'], flush=True); time.sleep(30)"],
            stdout=subprocess.PIPE, text=True, env=env)
        self.children.append(child)
        self.assertEqual(child.stdout.readline().strip(), by_id_key)
        self.assertTrue(hw_lock.is_locked(by_id_key, self.lock_dir))
        owner = hw_lock.read_owner(by_id_key, self.lock_dir)
        self.assertEqual(owner["pid"], child.pid)  # exec keeps the pid
        self.assertEqual(owner["owner"], "runner")
        busy = subprocess.run(
            [sys.executable, str(ROOT / "tools/hw_lock.py"), "run", "--port", f"/dev/serial/by-id/{by_id_key}",
             "--", "true"], capture_output=True, text=True, env=env)
        self.assertEqual(busy.returncode, 75)
        self.assertIn(f"pid {child.pid}", busy.stderr)
        child.kill()
        child.wait()
        deadline = time.monotonic() + 5
        while hw_lock.is_locked(by_id_key, self.lock_dir) and time.monotonic() < deadline:
            time.sleep(0.05)
        self.assertFalse(hw_lock.is_locked(by_id_key, self.lock_dir))


if __name__ == "__main__":
    unittest.main()
