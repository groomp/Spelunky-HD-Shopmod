"""Diagnostic: watches the level/screenState/subState fields at high
frequency, printing every distinct change with a timestamp as it
happens (flushed immediately - no buffering, no end-of-run dump), to
catch what the level field (+0x4405D4) actually reads through a
fresh-boot pregame-lobby -> Practice Mode click -> "0-4" -> real 1-1
transition. No countdown, no fixed run length - just keeps watching
until the process is stopped from outside, whenever the repro is
actually done.
"""
import sys
import os
import time

sys.path.insert(0, os.path.dirname(os.path.abspath(__file__)) + "/..")
from spawn_item import connect

GLOBAL_STATE_OFFSET = 0x15446C
LEVEL_OFFSET = 0x4405D4
SCREEN_STATE_OFFSET = 0x58
SUB_STATE_OFFSET = 0x5C
RESTART_TARGET_OFFSET = 0x44734C

POLL_INTERVAL = 0.005


def main():
    pm, base = connect()
    gs = pm.read_uint(base + GLOBAL_STATE_OFFSET)
    print("globalState=0x%x" % gs, flush=True)
    print("watching level/screenState/subState/restartTarget - no time limit, do the repro whenever ready", flush=True)
    print("%8s %8s %6s %6s %8s" % ("t", "level", "ss", "sub", "restart"), flush=True)

    t0 = time.time()
    last = None
    while True:
        t = time.time() - t0
        try:
            level = pm.read_int(gs + LEVEL_OFFSET)
            ss = pm.read_int(gs + SCREEN_STATE_OFFSET)
            sub = pm.read_int(gs + SUB_STATE_OFFSET)
            restart = pm.read_int(gs + RESTART_TARGET_OFFSET)
        except Exception:
            time.sleep(POLL_INTERVAL)
            continue
        cur = (level, ss, sub, restart)
        if cur != last:
            print("%8.3f %8d %6d %6d %8d" % (t, level, ss, sub, restart), flush=True)
            last = cur
        time.sleep(POLL_INTERVAL)


if __name__ == "__main__":
    main()
