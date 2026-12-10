#!/usr/bin/env python3
"""Bounded RA1 audio diagnostics: status, a test tone, stop and a microphone recording.
The tone volume is a share of the system cap; the speaker connected to header H1 is
the only audible check. `mic` records through the system capture path (optionally
while the speaker plays a tone) and `micresult` reads per-channel statistics."""
import argparse
import json
import re
import secrets
import sys
import time

from roundie_time import DeviceError, TransportError, open_serial, read_serial_reply, write_command


def parse_reply(line, request_id):
    prefix = f"!RA1 {request_id} ".encode()
    if not line.startswith(prefix):
        return None
    try:
        if not line.endswith(b"\n") or len(line) > REPLY_MAX:
            raise ValueError("length/framing")
        code_text, payload = line[len(prefix):].split(b" ", 1)
        code = int(code_text)
        status = json.loads(payload)
        for key in ("ready", "ack", "playing"):
            if status[key] not in (0, 1):
                raise ValueError(f"invalid {key}")
        for key in ("plays", "errors", "volume", "cap", "stream", "phase", "ring", "underruns", "pauses", "master"):
            if type(status[key]) is not int or status[key] < 0:
                raise ValueError(f"invalid {key}")
        if re.fullmatch(r"[0-9a-f]{6}", status["id"]) is None:
            raise ValueError("invalid id")
    except (ValueError, KeyError, TypeError) as error:
        raise TransportError(f"malformed audio response: {error}") from error
    if code != 0:
        raise DeviceError(f"audio command rejected ({code}): {status}")
    return status


REPLY_MAX = 1100


def parse_mic_result(line, request_id):
    prefix = f"!RA1 {request_id} 0 ".encode()
    if not line.startswith(prefix):
        return None
    try:
        result = json.loads(line[len(prefix):])
        for key in ("dump",) if "dump" in result else ("running", "done", "samples", "overruns", "frames", "ch"):
            result[key]
    except (ValueError, KeyError) as error:
        raise TransportError(f"malformed microphone result: {error}") from error
    return result


def parse_registers(line, request_id):
    prefix = f"!RA1 {request_id} 0 ".encode()
    if not line.startswith(prefix):
        return None
    try:
        regs = json.loads(line[len(prefix):])["regs"]
    except (ValueError, KeyError) as error:
        raise TransportError(f"malformed register dump: {error}") from error
    if re.fullmatch(r"([0-9a-f]{2}){70}", regs) is None:
        raise DeviceError(f"register dump failed: {regs}")
    return {f"{index:02x}": regs[2 * index:2 * index + 2] for index in range(70)}


def request(port, operation, timeout=4.0):
    if len(operation) > 40 or re.fullmatch(r"[A-Z0-9 ]+", operation) is None:
        raise DeviceError("invalid bounded audio command")
    request_id = secrets.token_hex(4)
    deadline = time.monotonic() + timeout
    write_command(port, f"!RA1 {request_id} {operation}")
    line = read_serial_reply(port, f"!RA1 {request_id} ".encode(), deadline, REPLY_MAX)
    if operation == "REGS":
        return parse_registers(line, request_id)
    if operation == "MICRESULT" or operation.startswith("MICDUMP "):
        return parse_mic_result(line, request_id)
    return parse_reply(line, request_id)


def main(argv=None):
    parser = argparse.ArgumentParser(description=__doc__)
    parser.add_argument("--port", required=True)
    commands = parser.add_subparsers(dest="command", required=True)
    commands.add_parser("status")
    commands.add_parser("stop")
    commands.add_parser("release", help="release the self-test stream, as an application unload would")
    stream = commands.add_parser("stream", help="a producer writes a tone into a stream; stall_ms goes quiet mid-way")
    stream.add_argument("frequency", type=int)
    stream.add_argument("duration_ms", type=int)
    stream.add_argument("volume", type=int)
    stream.add_argument("stall_ms", type=int)
    commands.add_parser("regs", help="ES8311 registers 0x00..0x45 as hex")
    melody = commands.add_parser("melody", help="a built-in melody, about 19 s, to judge the output by ear")
    melody.add_argument("volume", type=int, help="0..100, a share of the system cap")
    tone = commands.add_parser("tone")
    tone.add_argument("frequency", type=int, help="50..8000 Hz")
    tone.add_argument("duration_ms", type=int, help="10..5000 ms")
    tone.add_argument("volume", type=int, help="0..100, a share of the system cap")
    mic = commands.add_parser("mic", help="record through the capture path; read the result with micresult")
    mic.add_argument("rate", type=int, help="8000, 16000, 24000, 32000 or 48000")
    mic.add_argument("channels", type=int, help="1 (first microphone) or 2")
    mic.add_argument("duration_ms", type=int, help="100..10000 ms measured, after 100 ms of settling")
    mic.add_argument("tone_hz", type=int, nargs="?", default=0, help="a tone played meanwhile, 0: none")
    mic.add_argument("tone_volume", type=int, nargs="?", default=0, help="0..100, a share of the system cap")
    commands.add_parser("micresult", help="per-channel mean, RMS, peak and tone amplitude of the last mic run")
    args = parser.parse_args(argv)
    try:
        operation = {"status": "STATUS", "stop": "STOP", "regs": "REGS", "release": "RELEASE"}.get(args.command)
        if args.command == "stream":
            operation = f"STREAM {args.frequency} {args.duration_ms} {args.volume} {args.stall_ms}"
        if args.command == "melody":
            operation = f"MELODY {args.volume}"
        if args.command == "mic":
            operation = f"MIC {args.rate} {args.channels} {args.duration_ms} {args.tone_hz} {args.tone_volume}"
        if args.command == "micresult":
            operation = "MICRESULT"
        if args.command == "tone":
            operation = f"TONE {args.frequency} {args.duration_ms} {args.volume}"
        with open_serial(args.port) as port:
            print(json.dumps(request(port, operation), indent=2))
        return 0
    except TransportError as error:
        print(f"Transport error: {error}", file=sys.stderr)
        return 2
    except DeviceError as error:
        print(f"Device error: {error}", file=sys.stderr)
        return 1


if __name__ == "__main__":
    sys.exit(main())
