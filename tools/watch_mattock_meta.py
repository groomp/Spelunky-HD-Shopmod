"""Diagnostic: watches held_item/held_meta (global_state+PLAYER1_STATS_OFFSET
+0x88/+0x8c) for a mattock (class 510) being picked up naturally (walking
over a real spawned/floor one) and swung, to see whether held_meta tracks
durability/uses - and if so, what value a fresh pickup starts at. No
countdown - just waits for held_item to actually become 510.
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

WAIT_TIMEOUT_SECONDS = 600.0
POST_TRIGGER_SECONDS = 20.0
POLL_INTERVAL = 0.02
MATTOCK_CLASS = 510


def main():
    pm, base = connect()
    gs = pm.read_uint(base + GLOBAL_STATE_OFFSET)
    print("globalState=0x%x" % gs)
    print("Waiting (up to %ds) for held_item to become mattock (510) - walk over/pick one up..." % int(WAIT_TIMEOUT_SECONDS))

    t_wait0 = time.time()
    while time.time() - t_wait0 < WAIT_TIMEOUT_SECONDS:
        try:
            held = pm.read_int(gs + PLAYER1_STATS_OFFSET + HELD_ITEM_OFFSET)
        except Exception:
            time.sleep(POLL_INTERVAL)
            continue
        if held == MATTOCK_CLASS:
            break
        time.sleep(POLL_INTERVAL)
    else:
        print("timed out - held_item never became 510")
        return

    print("held_item==510 detected - watching held_meta for %.0fs (go swing it a few times)..." % POST_TRIGGER_SECONDS)
    samples = []
    t0 = time.time()
    last = None
    while time.time() - t0 < POST_TRIGGER_SECONDS:
        t = time.time() - t0
        try:
            held = pm.read_int(gs + PLAYER1_STATS_OFFSET + HELD_ITEM_OFFSET)
            meta = pm.read_int(gs + PLAYER1_STATS_OFFSET + HELD_META_OFFSET)
        except Exception:
            time.sleep(POLL_INTERVAL)
            continue
        cur = (held, meta)
        if cur != last:
            samples.append((t, cur))
            last = cur
        time.sleep(POLL_INTERVAL)

    print("captured %d distinct samples over %.2fs" % (len(samples), samples[-1][0] if samples else 0))
    print("%8s %10s %10s" % ("t", "held_item", "held_meta"))
    for t, (held, meta) in samples:
        print("%8.3f %10d %10d" % (t, held, meta))


if __name__ == "__main__":
    main()
