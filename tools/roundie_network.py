#!/usr/bin/env python3
"""Stores Wi-Fi networks on a development image and drives the radio (RN1).

The password is asked for on the terminal, so it is never a command argument,
and is not printed. It crosses the USB cable unencrypted and is kept in the
device's NVS, which is not encrypted.
"""
import argparse
import base64
import getpass
import json
import secrets
import sys
import time

from roundie_time import TransportError, open_serial, read_serial_reply, write_command

MAX_REPLY = 512


def encode(text):
    return base64.b64encode(text.encode("utf-8")).decode("ascii")


def command_line(request_id, args, ask_ssid=input, ask_password=getpass.getpass):
    words = ["!RN1", request_id, args.operation.upper()]
    if args.operation == "connect":
        words.append(str(args.seconds))
    elif args.operation in ("add", "remove"):
        words.append(encode(args.ssid if args.ssid is not None else ask_ssid("SSID: ")))
    if args.operation == "add":
        password = ask_password("Password (empty for an open network): ")
        words.append(encode(password) if password else "-")
    return " ".join(words)


def parse_reply(line, request_id):
    prefix = f"!RN1 {request_id} ".encode("ascii")
    if not line.startswith(prefix):
        raise TransportError("unexpected reply")
    result, _, body = line[len(prefix):].decode("ascii").strip().partition(" ")
    reply = json.loads(body)
    if "ssids" in reply:
        reply["ssids"] = [base64.b64decode(ssid).decode("utf-8", "replace") for ssid in reply["ssids"]]
    return result, reply


def main(argv=None):
    parser = argparse.ArgumentParser(description=__doc__.splitlines()[0])
    parser.add_argument("--port", default="/dev/ttyACM0")
    commands = parser.add_subparsers(dest="operation", required=True)
    for name in ("status", "list", "on", "off"):
        commands.add_parser(name)
    for name in ("add", "remove"):
        commands.add_parser(name).add_argument("ssid", nargs="?", help="asked for when absent")
    commands.add_parser("connect").add_argument("seconds", type=int, help="keep the network wanted (1..600)")
    args = parser.parse_args(argv)
    request_id = secrets.token_hex(4)
    line = command_line(request_id, args)
    try:
        with open_serial(args.port) as port:
            write_command(port, line)
            reply = read_serial_reply(port, f"!RN1 {request_id} ".encode("ascii"), time.monotonic() + 10, MAX_REPLY)
        result, body = parse_reply(reply, request_id)
    except (TransportError, ValueError) as error:
        print(f"error: {error}", file=sys.stderr)
        return 1
    print(result, json.dumps(body, ensure_ascii=False))
    return 0 if result == "OK" else 1


if __name__ == "__main__":
    sys.exit(main())
