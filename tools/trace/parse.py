#!/usr/bin/env python3
"""ESP-IDF's sysviewtrace_proc.py, tolerant of lost task descriptions.

A capture that overflowed (sdkconfig.trace.defaults never waits for room)
can lose the TASK_INFO events SystemView sends when recording starts; the
IDF parser then stops at the first switch to that task ("Start exec unknown
task"). Here such a task is named task_0x<id> and parsing goes on. Same
arguments as sysviewtrace_proc.py (docs/performance-tracing.md):

    tools/trace/parse.py -w 0 -j -b roundie_rep.elf file://cpu0.svdat file://cpu1.svdat > trace.json
"""
import os
import runpy
import sys

TOOL = os.path.join(os.environ["IDF_PATH"], "tools", "esp_app_trace")
sys.path.insert(0, TOOL)

import espytrace.sysview as sysview  # noqa: E402


class Tasks(dict):
    def __contains__(self, tid):
        return True

    def __missing__(self, tid):
        return "task_0x%x" % tid


original_init = sysview.SysViewTraceDataParser.__init__


def tolerant_init(self, *arguments, **keywords):
    original_init(self, *arguments, **keywords)
    self.tasks_info = Tasks()


sysview.SysViewTraceDataParser.__init__ = tolerant_init
sys.argv[0] = os.path.join(TOOL, "sysviewtrace_proc.py")
runpy.run_path(sys.argv[0], run_name="__main__")
