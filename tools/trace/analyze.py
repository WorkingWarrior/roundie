#!/usr/bin/env python3
"""Summarize a SystemView trace of the Roundie firmware (docs/performance-tracing.md).

Input: the JSON of ESP-IDF's sysviewtrace_proc.py (-j), through parse.py, for one capture:

    tools/trace/parse.py -w 0 -j -b roundie_rep.elf file://cpu0.svdat file://cpu1.svdat > trace.json
    tools/trace/analyze.py trace.json [--skip 1.0] [--json out.json]

Output, all times in microseconds:
- marks: duration of each roundie_trace.h mark (begin to end, same core and
  context), count, mean, median, p90, p99, max;
- wake: for every give of the executor's wake semaphore by another task, the
  time until the executor runs, split by whether that give made it ready
  (it was blocked) or not (it was already ready or running);
- ready: from the executor's "ready" to its "running", by what made it ready
  (a task, an interrupt, or the tick on core 0);
- dispatch: per callback, from the executor starting to run to entering
  on_event, and from on_event's return to the end of that step;
- overflows: SystemView overflow events (target buffer full: events lost).

The trace build never waits for room in the buffer (sdkconfig.trace.defaults):
a saturated link drops events and records an overflow. Every measurement
whose interval contains an overflow event may pair the wrong events, so it
is discarded and counted under "discarded".

The first --skip seconds are left out: `esp sysview start` halts both cores
while it sets the capture up. With --loaded only the time from the first
callback to the last counts: an application is loaded (an idle executor
waits for ticks on purpose).
"""
import argparse
import bisect
import collections
import json
import sys

TASK_START_EXEC = 4
TASK_START_READY = 6
TASK_INFO = 9
OVERFLOW = 1
USER_START = 15
USER_STOP = 16
QUEUE_SEND = 53  # xQueueGenericSend (a semaphore give)
QUEUE_RECEIVE = 49  # xQueueGenericReceive (a semaphore take)
MARKS = {1: "step", 2: "callback", 3: "motion_lock", 4: "motion_read", 5: "calibrate"}
EXECUTOR = "rep_executor"


def stats(values):
    if not values:
        return {"count": 0}
    values = sorted(values)
    count = len(values)
    return {
        "count": count,
        "mean": round(sum(values) / count, 1),
        "median": values[count // 2],
        "p90": values[min(count - 1, count * 9 // 10)],
        "p99": values[min(count - 1, count * 99 // 100)],
        "max": values[-1],
    }


def analyze(events, skip, loaded=False):
    tasks = {}
    for event in events:
        if event["id"] == TASK_INFO:
            tasks[event["params"]["name"]] = event["params"]["tid"]
    # A capture that overflowed may have lost the task descriptions; then
    # tools/trace/parse.py names a task task_0x<id>, and the executor is the
    # context that records the step mark.
    executor_name = EXECUTOR
    if EXECUTOR not in tasks:
        for event in events:
            if event["id"] == USER_START and event["params"]["user_id"] == 1:
                executor_name = event["ctx_name"]
                break
    executor = tasks.get(executor_name)
    if executor is None and executor_name.startswith("task_0x"):
        executor = int(executor_name[len("task_0x"):], 16)
    events = [event for event in events if event["ts"] >= skip]
    if loaded:
        callbacks = [event["ts"] for event in events
                     if event["id"] in (USER_START, USER_STOP) and event["params"]["user_id"] == 2 and
                     event["ctx_name"] == executor_name]
        if callbacks:
            events = [event for event in events if callbacks[0] <= event["ts"] <= callbacks[-1]]
    us = lambda seconds: round(seconds * 1e6)  # noqa: E731
    overflows = [event["ts"] for event in events if event["id"] == OVERFLOW]
    discarded = collections.Counter()

    def valid(kind, started, ended):
        if bisect.bisect_left(overflows, started) != bisect.bisect_right(overflows, ended):
            discarded[kind] += 1
            return False
        return True

    # Marks: begin/end pairs per (core, context, mark).
    marks = collections.defaultdict(list)
    open_marks = {}
    for event in events:
        if event["id"] in (USER_START, USER_STOP):
            key = (event["core_id"], event["ctx_name"], event["params"]["user_id"])
            if event["id"] == USER_START:
                open_marks[key] = event["ts"]
            elif key in open_marks:
                started = open_marks.pop(key)
                name = MARKS.get(key[2], str(key[2]))
                if valid("mark " + name, started, event["ts"]):
                    marks[name].append(us(event["ts"] - started))

    # The executor's wake semaphore: the queue it takes with a timeout most.
    takes = collections.Counter(event["params"].get("xQueue") for event in events
                                if event["id"] == QUEUE_RECEIVE and event["ctx_name"] == executor_name and
                                event["params"].get("xTicksToWait", 0) != 0)
    wake_queue = takes.most_common(1)[0][0] if takes else None

    wake = collections.defaultdict(list)
    ready = collections.defaultdict(list)
    dispatch_in = []
    dispatch_out = []
    pending_gives = []
    ready_since = None
    ready_by = None
    running_since = None
    callback_end = None
    for event in events:
        ident = event["id"]
        params = event["params"]
        if ident == QUEUE_SEND and params.get("xQueue") == wake_queue and event["ctx_name"] != executor_name:
            pending_gives.append([event["ts"], event["ctx_name"], False])
        elif ident == TASK_START_READY and params.get("tid") == executor and ready_since is None:
            ready_since = event["ts"]
            ready_by = "irq:" + event["ctx_name"] if event["in_irq"] else event["ctx_name"]
            for give in pending_gives:
                if event["ts"] - give[0] < 0.0002:
                    give[2] = True
        elif ident == TASK_START_EXEC and params.get("tid") == executor:
            if ready_since is not None and valid("ready", ready_since, event["ts"]):
                ready[ready_by].append(us(event["ts"] - ready_since))
            for given, source, made_ready in pending_gives:
                if valid("wake", given, event["ts"]):
                    wake[(source, "made ready" if made_ready else "already ready")].append(us(event["ts"] - given))
            pending_gives = []
            ready_since = None
            running_since = event["ts"]
            callback_end = None
        elif ident == USER_START and params.get("user_id") == 2 and event["ctx_name"] == executor_name:
            if running_since is not None and valid("dispatch", running_since, event["ts"]):
                dispatch_in.append(us(event["ts"] - running_since))
            running_since = None
        elif ident == USER_STOP and params.get("user_id") == 2 and event["ctx_name"] == executor_name:
            callback_end = event["ts"]
        elif ident == USER_STOP and params.get("user_id") == 1 and event["ctx_name"] == executor_name:
            if callback_end is not None and valid("dispatch", callback_end, event["ts"]):
                dispatch_out.append(us(event["ts"] - callback_end))
            callback_end = None

    span = events[-1]["ts"] - events[0]["ts"] if events else 0
    return {
        "span_s": round(span, 2),
        "overflows": sum(1 for event in events if event["id"] == OVERFLOW),
        "marks": {name: stats(values) for name, values in sorted(marks.items())},
        "wake": {f"{source} / {kind}": stats(values) for (source, kind), values in sorted(wake.items())},
        "ready": {source: stats(values) for source, values in sorted(ready.items())},
        "dispatch": {"run_to_callback": stats(dispatch_in), "callback_to_step_end": stats(dispatch_out)},
        "discarded": dict(sorted(discarded.items())),
    }


def main():
    parser = argparse.ArgumentParser(description=__doc__, formatter_class=argparse.RawDescriptionHelpFormatter)
    parser.add_argument("trace", help="sysviewtrace_proc.py -j output")
    parser.add_argument("--skip", type=float, default=1.0, help="seconds left out at the start")
    parser.add_argument("--loaded", action="store_true", help="only while an application is loaded")
    parser.add_argument("--json", help="write the summary here too")
    args = parser.parse_args()
    with open(args.trace) as stream:
        events = json.load(stream)["events"]
    summary = analyze(events, args.skip, args.loaded)
    text = json.dumps(summary, indent=1)
    if args.json:
        with open(args.json, "w") as stream:
            stream.write(text)
    print(text)
    return 0


if __name__ == "__main__":
    sys.exit(main())
