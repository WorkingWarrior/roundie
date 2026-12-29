#!/usr/bin/env python3
"""Idle discipline of a SystemView trace (docs/performance-tracing.md, roadmap E5b).

Input: the JSON of tools/trace/parse.py (-j) for one capture.

    tools/trace/idle.py trace.json [--skip 1.0] [--json out.json]

Per core, from the scheduler events of SystemView (task start, idle, interrupt
enter/exit):
- busy: the share of the window the core was not idle (tasks and interrupts);
- runs per second of each task: how often the scheduler switched it in (a
  wake, or a resume after preemption);
- CPU share of each task (interrupts that preempted it excluded);
- interrupts per second by name;
- idle spans: from the core going idle to the next task switched in
  ("to task"), and to the next interrupt or task ("quiet"); a light sleep or
  any power state can only use a quiet span.

Tasks of the trace build itself (trace_cal, trace_sleep) are reported but
excluded from the totals ("without trace tasks"). Spans or runs that contain
a SystemView overflow are discarded and counted.
"""
import argparse
import bisect
import collections
import json

TASK_START_EXEC = 4
TASK_INFO = 9
ISR_ENTER = 2
ISR_EXIT = 3
OVERFLOW = 1
IDLE = 17
ISR_TO_SCHEDULER = 18
TRACE_TASKS = ("trace_cal", "trace_sleep")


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


def analyze(events, skip):
    names = {}
    for event in events:
        if event["id"] == TASK_INFO:
            names[event["params"]["tid"]] = event["params"]["name"]
    events = [event for event in events if event["ts"] >= skip]
    if not events:
        return {}
    start = events[0]["ts"]
    end = events[-1]["ts"]
    seconds = end - start
    overflows = sorted(event["ts"] for event in events if event["id"] == OVERFLOW)

    def clean(first, last):
        return bisect.bisect_left(overflows, first) == bisect.bisect_right(overflows, last)

    us = lambda value: round(value * 1e6)  # noqa: E731
    result = {"seconds": round(seconds, 3), "overflows": len(overflows), "cores": {}}
    for core in (0, 1):
        stream = [event for event in events if event["core_id"] == core]
        runs = collections.Counter()
        task_time = collections.defaultdict(float)
        isr_count = collections.Counter()
        isr_time = 0.0
        idle_time = 0.0
        to_task = []
        quiet = []
        discarded = 0
        current = None  # tid, or "idle"; None until the first switch
        since = None  # when the current context (task or idle) last resumed
        idle_since = None  # when the core went idle (span to the next task)
        quiet_since = None  # when the core went idle or an interrupt left it idle
        depth = 0
        isr_since = None
        for event in stream:
            ident = event["id"]
            ts = event["ts"]
            if ident == ISR_ENTER:
                if depth == 0:
                    if current is not None and since is not None:
                        if current == "idle":
                            idle_time += ts - since
                        else:
                            task_time[current] += ts - since
                    if current == "idle" and quiet_since is not None:
                        if clean(quiet_since, ts):
                            quiet.append(us(ts - quiet_since))
                        else:
                            discarded += 1
                        quiet_since = None
                    isr_since = ts
                depth += 1
                isr_count[event["ctx_name"]] += 1
                continue
            if ident in (ISR_EXIT, ISR_TO_SCHEDULER):
                if depth > 0:
                    depth -= 1
                    if depth == 0:
                        if isr_since is not None:
                            isr_time += ts - isr_since
                        since = ts
                        if current == "idle":
                            quiet_since = ts
                continue
            if ident == TASK_START_EXEC:
                tid = event["params"]["tid"]
                if current is not None and since is not None and depth == 0:
                    if current == "idle":
                        idle_time += ts - since
                    else:
                        task_time[current] += ts - since
                if current == "idle" and idle_since is not None:
                    if clean(idle_since, ts):
                        to_task.append(us(ts - idle_since))
                    else:
                        discarded += 1
                    if quiet_since is not None and clean(quiet_since, ts):
                        quiet.append(us(ts - quiet_since))
                if current != tid:
                    runs[tid] += 1
                current = tid
                since = ts
                idle_since = None
                quiet_since = None
                depth = 0
                continue
            if ident == IDLE:
                if current is not None and current != "idle" and since is not None and depth == 0:
                    task_time[current] += ts - since
                current = "idle"
                since = ts
                idle_since = ts
                quiet_since = ts
                depth = 0
        if current == "idle" and since is not None:
            idle_time += end - since
        name = lambda tid: names.get(tid, "task_0x%x" % tid)  # noqa: E731
        tasks = {}
        for tid in set(runs) | set(task_time):
            tasks[name(tid)] = {
                "runs_per_s": round(runs[tid] / seconds, 1),
                "cpu_pct": round(100.0 * task_time[tid] / seconds, 3),
            }
        trace_runs = sum(runs[tid] for tid in runs if name(tid) in TRACE_TASKS)
        trace_cpu = sum(task_time[tid] for tid in task_time if name(tid) in TRACE_TASKS)
        result["cores"][str(core)] = {
            "busy_pct": round(100.0 * (1.0 - idle_time / seconds), 3),
            "busy_pct_without_trace_tasks": round(100.0 * (1.0 - (idle_time + trace_cpu) / seconds), 3),
            "isr_pct": round(100.0 * isr_time / seconds, 3),
            "runs_per_s": round(sum(runs.values()) / seconds, 1),
            "runs_per_s_without_trace_tasks": round((sum(runs.values()) - trace_runs) / seconds, 1),
            "tasks": dict(sorted(tasks.items(), key=lambda item: -item[1]["runs_per_s"])),
            "isr_per_s": {key: round(value / seconds, 1) for key, value in isr_count.most_common()},
            "idle_to_task_us": stats(to_task),
            "idle_quiet_us": stats(quiet),
            "discarded": discarded,
        }
    return result


def main():
    parser = argparse.ArgumentParser(description=__doc__, formatter_class=argparse.RawDescriptionHelpFormatter)
    parser.add_argument("trace", help="tools/trace/parse.py -j output")
    parser.add_argument("--skip", type=float, default=1.0, help="seconds left out at the start")
    parser.add_argument("--json", help="write the summary here too")
    args = parser.parse_args()
    with open(args.trace) as source:
        events = json.load(source)["events"]
    summary = analyze(events, args.skip)
    text = json.dumps(summary, indent=1)
    print(text)
    if args.json:
        with open(args.json, "w") as out:
            out.write(text + "\n")


if __name__ == "__main__":
    main()
