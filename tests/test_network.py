import argparse
import pathlib
import subprocess
import sys
import tempfile
import unittest

ROOT = pathlib.Path(__file__).resolve().parents[1]
COMPONENT = ROOT / "components/roundie_network"
sys.path.insert(0, str(ROOT / "tools"))

import roundie_network
import roundie_serial_hub


class NetworkTest(unittest.TestCase):
    def test_policy_store_and_commands(self):
        with tempfile.TemporaryDirectory() as temporary:
            program = pathlib.Path(temporary) / "network"
            sources = [COMPONENT / name for name in ("policy.c", "credentials.c", "command.c")]
            subprocess.run(["cc", "-std=gnu2x", "-Wall", "-Wextra", "-Werror", "-g",
                            "-fsanitize=address,undefined", f"-I{COMPONENT / 'include'}",
                            ROOT / "tests/test_network.c", *sources, "-o", program], check=True)
            subprocess.run([program], check=True)

    def test_host_command_and_reply(self):
        args = argparse.Namespace(operation="add", ssid="home")
        line = roundie_network.command_line("0123abcd", args, ask_password=lambda _: "password1")
        self.assertEqual(line, "!RN1 0123abcd ADD aG9tZQ== cGFzc3dvcmQx")
        result, body = roundie_network.parse_reply(b'!RN1 0123abcd OK {"ssids":["aG9tZQ=="]}\r\n', "0123abcd")
        self.assertEqual((result, body["ssids"]), ("OK", ["home"]))

    def test_hub_log_keeps_no_network_data(self):
        for line in ("!RN1 0123abcd ADD aG9tZQ== cGFzc3dvcmQx", "!RN1 0123abcd REMOVE aG9tZQ==",
                     '!RN1 0123abcd OK {"ssids":["aG9tZQ=="]}'):
            self.assertNotIn("aG9tZQ", roundie_serial_hub.redact(line))
        self.assertEqual(roundie_serial_hub.redact("!RN1 0123abcd STATUS"), "!RN1 0123abcd STATUS")


if __name__ == "__main__":
    unittest.main()
