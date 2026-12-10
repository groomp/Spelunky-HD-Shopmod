"""Looks for an int32 counter that changes smoothly (monotonically,
many small steps) over ~2.5s after the boss lock clears - a tick-based
fade counter, not restricted to a [0,1] float range or a single change
(unlike find_fade.py/find_fade2.py, which had bugs excluding exactly this
shape). Scans both global_state and the renderer object.
"""
import sys
import os
import time
import struct

sys.path.insert(0, os.path.dirname(os.path.abspath(__file__)) + "/..")
from spawn_item import connect

GLOBAL_STATE_STATIC_OFFSET = 0x15446C
SCAN_SIZE = 0x8000
POLL_INTERVAL = 0.02
CAPTURE_SECONDS = 3.5


def main():
    pm, base = connect()
    gs = pm.read_int(base + GLOBAL_STATE_STATIC_OFFSET)
    renderer = pm.read_uint(gs + 0x4C)
    print("globalState=0x%x renderer=0x%x" % (gs, renderer))

    print("waiting for boss lock to start...")
    while True:
        screenState = pm.read_int(gs + 0x58)
        level = pm.read_int(gs + 0x4405D4)
        subState = pm.read_int(gs + 0x5C)
        if screenState == 0 and subState != 0 and level in (15, 16, 19, 20):
            print("lock detected (level=%d subState=%d) - capturing..." % (level, subState))
            break
        time.sleep(0.01)

    gs_snaps = []
    rend_snaps = []
    t0 = time.time()
    while time.time() - t0 < CAPTURE_SECONDS:
        try:
            g = pm.read_bytes(gs, SCAN_SIZE)
            r = pm.read_bytes(renderer, SCAN_SIZE)
        except Exception:
            break
        t = time.time() - t0
        gs_snaps.append((t, g))
        rend_snaps.append((t, r))
        time.sleep(POLL_INTERVAL)

    print("captured %d snapshots over %.2fs" % (len(gs_snaps), gs_snaps[-1][0] if gs_snaps else 0))

    def analyze(label, snaps):
        candidates = []
        for off in range(0, SCAN_SIZE - 4, 4):
            vals = [struct.unpack_from("<i", data, off)[0] for t, data in snaps]
            distinct = sorted(set(vals))
            if len(distinct) < 8:
                continue  # want something that changes many times, not a flag
            # must be small-ish values (plausible frame/tick counter, not a pointer/huge number)
            if max(abs(v) for v in distinct) > 100000:
                continue
            diffs = [vals[i+1] - vals[i] for i in range(len(vals)-1)]
            nonzero = [d for d in diffs if d != 0]
            if not nonzero:
                continue
            increasing = all(d >= 0 for d in nonzero)
            decreasing = all(d <= 0 for d in nonzero)
            if increasing or decreasing:
                candidates.append((off, vals[0], vals[-1], len(distinct), "inc" if increasing else "dec"))
        print("%s: %d monotonic int candidates:" % (label, len(candidates)))
        for off, first, last, ndistinct, direction in candidates[:40]:
            print("  +0x%x: %d -> %d (%d distinct values, %s)" % (off, first, last, ndistinct, direction))

    analyze("global_state", gs_snaps)
    analyze("renderer", rend_snaps)


if __name__ == "__main__":
    main()
