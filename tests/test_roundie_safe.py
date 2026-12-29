import io
import json
from pathlib import Path
import sys
import time
import unittest
from unittest.mock import patch

sys.path.insert(0, str(Path(__file__).resolve().parents[1] / "tools"))
import roundie_safe as tool


def status():
    return dict(safe=1, retained=1, persistence=1, skip_gui=0, trial=0,
                test_build=0, restart=0, failures=3, fault_remaining=0, app_blocked=1, app_faults=2,
                elf="a" * 64, other_elf="b" * 64, running="ota_1", reason="boot_loop")


def reply(state=None, code=0):
    return f"!RS1 1234abcd {code} {json.dumps(state or status())}\n".encode()


class SafeToolTests(unittest.TestCase):
    def test_addressing_schema_and_failure(self):
        self.assertEqual(tool.parse_reply(reply(), "1234abcd"), status())
        self.assertIsNone(tool.parse_reply(reply(), "ffffffff"))
        with_app = {**status(), "fault_app": "org.roundie.ui"}
        self.assertEqual(tool.parse_reply(reply(with_app), "1234abcd"), with_app)
        for bad in (reply()[:-1], b"!RS1 1234abcd 0 {}\n", reply({**status(), "safe": 2}),
                    reply({**status(), "failures": 4}), reply({**status(), "elf": "bad"}),
                    reply({**status(), "app_faults": 4}), reply({**status(), "app_blocked": 2}),
                    reply({**status(), "fault_app": 'bad"id'})):
            with self.subTest(bad=bad), self.assertRaises(tool.TransportError):
                tool.parse_reply(bad, "1234abcd")
        with self.assertRaises(tool.DeviceError):
            tool.parse_reply(reply(code=258), "1234abcd")

    def test_single_bounded_request_uses_shared_transport(self):
        class Port:
            incoming = bytearray(b"ordinary log\n" + reply())
            writes = 0
            def write(self, data):
                self.writes += 1
                assert data == b"\n!RS1 1234abcd STATUS\n"
                return len(data)
            def read(self, size):
                data = bytes(self.incoming[:size])
                del self.incoming[:size]
                return data
        port = Port()
        with patch.object(tool.secrets, "token_hex", return_value="1234abcd"):
            self.assertEqual(tool.request(port, "STATUS"), status())
        self.assertEqual(port.writes, 1)

    def test_a_reply_up_to_the_firmware_buffer_is_read(self):
        class Port:
            def __init__(self, incoming):
                self.incoming = bytearray(incoming)
            def write(self, data):
                return len(data)
            def read(self, size):
                data = bytes(self.incoming[:size])
                del self.incoming[:size]
                return data
        # A HEALTH reply longer than 1024 bytes (seen on 0.3.200: 1096).
        wide = {**status(), "padding": "p" * 1100}
        line = reply(wide)
        self.assertGreater(len(line), 1024)
        self.assertLessEqual(len(line), tool.MAX_REPLY)
        with patch.object(tool.secrets, "token_hex", return_value="1234abcd"):
            self.assertEqual(tool.request(Port(line), "HEALTH")["padding"], "p" * 1100)
        too_wide = reply({**status(), "padding": "p" * tool.MAX_REPLY})
        with patch.object(tool.secrets, "token_hex", return_value="1234abcd"), \
                self.assertRaises(tool.TransportError):
            tool.request(Port(too_wide), "HEALTH", timeout=0.5)

    def test_timeout_never_retries_mutation(self):
        class Port:
            writes = 0
            def write(self, data):
                self.writes += 1
                return len(data)
            def read(self, size):
                time.sleep(0.001)
                return b""
        port = Port()
        with self.assertRaises(tool.TransportError):
            tool.request(port, "REQUEST", timeout=0.02)
        self.assertEqual(port.writes, 1)

    def test_cli_checks_identity_before_open(self):
        with patch.object(tool, "open_serial") as opened, patch("sys.stderr", new_callable=io.StringIO):
            self.assertEqual(tool.main(["--port", "HOST_ONLY", "select", "ota_0", "--elf", "bad"]), 3)
            opened.assert_not_called()

    def test_diagnostic_frames(self):
        frame = b'!RS1 1234abcd 0 {"cause":{"valid":0},"previous":{"valid":1}}\n'
        self.assertEqual(tool.parse_reply(frame, "1234abcd")["previous"], {"valid": 1})
        with self.assertRaises(tool.TransportError):
            tool.parse_reply(b'!RS1 1234abcd 0 {"other":1}\n', "1234abcd")

    def test_cli_read_only_diagnostics(self):
        for command, operation in (("history", "HISTORY"), ("cause", "CAUSE"), ("crash-stored", "CRASH STORED")):
            with patch.object(tool, "open_serial"), patch.object(tool, "request", return_value={}) as sent, \
                    patch("sys.stdout", new_callable=io.StringIO):
                self.assertEqual(tool.main(["--port", "HOST_ONLY", command]), 0)
                self.assertEqual(sent.call_args.args[1], operation)


if __name__ == "__main__":
    unittest.main()
