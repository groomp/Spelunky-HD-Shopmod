"""Diagnostic: watches held_item/held_meta at high frequency, printing
every distinct change with a timestamp, to see exactly what sequence of
values occurs around a boss-warp (paste grant). No countdown - starts
watching immediately and just keeps a rolling log; run for a fixed
window and dump everything captured.
"""
import sys
import os
import time

sys.path.insert(0, os.path.dirname(os.path.abspath(__file__)) + "/..")
from spawn_item import connect

GLOBAL_STATE_OFFSET = 0x15446C
PLAYER1_STATS_OFFSET = 0x440694
HELD_ITEM_OFFSET = 0x88
HELD_META_OFFSET = 0x8C
SCREEN_STATE_OFFSET = 0x58

RUN_SECONDS = 25.0
POLL_INTERVAL = 0.005


def main():
    pm, base = connect()
    gs = pm.read_uint(base + GLOBAL_STATE_OFFSET)
    print("globalState=0x%x" % gs)
    print("watching held_item/held_meta/screenState for %.0fs - warp now" % RUN_SECONDS)

    samples = []
    t0 = time.time()
    last = None
    while time.time() - t0 < RUN_SECONDS:
        t = time.time() - t0
        try:
            held = pm.read_int(gs + PLAYER1_STATS_OFFSET + HELD_ITEM_OFFSET)
            meta = pm.read_int(gs + PLAYER1_STATS_OFFSET + HELD_META_OFFSET)
            ss = pm.read_int(gs + SCREEN_STATE_OFFSET)
        except Exception:
            time.sleep(POLL_INTERVAL)
            continue
        cur = (held, meta, ss)
        if cur != last:
            samples.append((t, cur))
            last = cur
        time.sleep(POLL_INTERVAL)

    print("captured %d distinct samples over %.2fs" % (len(samples), samples[-1][0] if samples else 0))
    print("%8s %10s %10s %6s" % ("t", "held_item", "held_meta", "ss"))
    for t, (held, meta, ss) in samples:
        print("%8.3f %10d %10d %6d" % (t, held, meta, ss))


if __name__ == "__main__":
    main()
