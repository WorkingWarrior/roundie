#!/usr/bin/env python3
"""RE1 DISPATCH: dispatch histograms of the current application instance.

Diagnostic firmware only (CONFIG_ROUNDIE_DISPATCH_HISTOGRAM,
docs/performance-tracing.md section 10.9). Per kind (callback duration and
queue latency): count, exact maximum, sum, and the non-empty bins of 8 us up
to 4088 us plus one overflow bin. Read it after the instance has stopped:
the firmware copies the bins in pieces. Firmware without the option answers
the unknown command with a STATUS frame; request() then raises Unsupported.
"""
import argparse
import json
import math
import re
import secrets
import time
from roundie_time import DeviceError, TransportError, open_serial, read_serial_reply, write_command

BIN_US = 8  # ROUNDIE_DISPATCH_BIN_US
BINS = 512  # ROUNDIE_DISPATCH_BINS; the last one is the overflow bin
KINDS = ("callback", "latency")
REPLY_LIMIT = 24576  # firmware DISPATCH_RESPONSE plus framing


class Unsupported(DeviceError):
    """The firmware has no DISPATCH command (option off)."""


def parse_kind(value):
    count, maximum, total, pairs = value
    bins = [0] * BINS
    for index, number in pairs:
        if not 0 <= index < BINS or number <= 0 or bins[index] != 0:
            raise ValueError("bin")
        bins[index] = number
    for number in (count, maximum, total):
        if type(number) is not int or number < 0:
            raise ValueError("summary")
    if sum(bins) != count:
        raise ValueError("bins do not add up to the count")
    if count > 0 and roundie_bin(maximum) != max(i for i, n in enumerate(bins) if n):
        raise ValueError("maximum outside the highest bin")
    return {"count": count, "max_us": maximum, "sum_us": total, "bins": bins}


def roundie_bin(value_us):
    return min(value_us // BIN_US, BINS - 1)


def parse(result):
    return {"instance": int(result["instance"]), "first_us": int(result["first_us"]),
            **{kind: parse_kind(result[kind]) for kind in KINDS}}


def request(port, timeout=6):
    identity = secrets.token_hex(4)
    prefix = f"!RE1 {identity} ".encode()
    write_command(port, f"!RE1 {identity} DISPATCH")
    line = read_serial_reply(port, prefix, time.monotonic() + timeout, REPLY_LIMIT)
    try:
        code, payload = line[len(prefix):].split(b" ", 1)
        if re.fullmatch(rb"-?[0-9]{1,10}", code) is None:
            raise ValueError("code")
        result = json.loads(payload)
        if int(code) == 0 and "callback" not in result:
            raise Unsupported("firmware has no RE1 DISPATCH")
    except (ValueError, KeyError, TypeError) as error:
        raise TransportError(f"malformed dispatch diagnostics: {error}") from error
    if int(code) != 0:
        raise DeviceError(f"DISPATCH rejected ({int(code)})")
    try:
        return parse(result)
    except (ValueError, KeyError, TypeError) as error:
        raise TransportError(f"malformed dispatch diagnostics: {error}") from error


# ---- statistics of one histogram ------------------------------------------

def merge(histograms):
    """Pools histograms of one kind (runs of one boot)."""
    merged = {"count": 0, "max_us": 0, "sum_us": 0, "bins": [0] * BINS}
    for histogram in histograms:
        merged["count"] += histogram["count"]
        merged["sum_us"] += histogram["sum_us"]
        merged["max_us"] = max(merged["max_us"], histogram["max_us"])
        merged["bins"] = [a + b for a, b in zip(merged["bins"], histogram["bins"])]
    return merged


def quantile(histogram, q):
    """Upper edge of the bin holding the ceil(q * N)-th smallest value, never
    above the exact maximum: an upper bound, at most one bin (8 us) high."""
    count = histogram["count"]
    if count == 0:
        raise ValueError("empty histogram")
    rank = max(1, math.ceil(q * count))
    seen = 0
    for index, number in enumerate(histogram["bins"]):
        seen += number
        if seen >= rank:
            if index == BINS - 1:
                return histogram["max_us"]
            return min((index + 1) * BIN_US, histogram["max_us"])
    raise ValueError("bins do not add up to the count")


def summary(histogram):
    return {"count": histogram["count"], "p50_us": quantile(histogram, 0.50), "p99_us": quantile(histogram, 0.99),
            "p999_us": quantile(histogram, 0.999), "mean_us": histogram["sum_us"] / histogram["count"],
            "max_us": histogram["max_us"]}


def main():
    parser = argparse.ArgumentParser(description=__doc__)
    parser.add_argument("--port", required=True)
    args = parser.parse_args()
    with open_serial(args.port) as port:
        result = request(port)
    printable = {"instance": result["instance"], "first_us": result["first_us"]}
    for kind in KINDS:
        printable[kind] = summary(result[kind]) if result[kind]["count"] else {"count": 0}
    print(json.dumps(printable, indent=2))


if __name__ == "__main__":
    main()
