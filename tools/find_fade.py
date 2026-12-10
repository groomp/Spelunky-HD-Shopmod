"""Watches for a boss-practice warp starting (subState going non-zero
while standing in the boss level), then captures the renderer object's
memory at high frequency for ~2 seconds afterward, looking for values
that change smoothly/monotonically - candidates for a screen-fade timer.
Run this, then trigger an Olmec/Yama warp.
"""
import sys
import os
import time
import struct

sys.path.insert(0, os.path.dirname(os.path.abspath(__file__)) + "/..")
from spawn_item import connect

GLOBAL_STATE_STATIC_OFFSET = 0x15446C
SCAN_SIZE = 0x4000
POLL_INTERVAL = 0.02
CAPTURE_SECONDS = 2.5


def main():
    pm, base = connect()
    gs = pm.read_int(base + GLOBAL_STATE_STATIC_OFFSET)
    renderer = pm.read_uint(gs + 0x4C)
    print("globalState=0x%x renderer=0x%x, scanning 0x%x bytes" % (gs, renderer, SCAN_SIZE))

    print("waiting for boss lock to start...")
    while True:
        screenState = pm.read_int(gs + 0x58)
        level = pm.read_int(gs + 0x4405D4)
        subState = pm.read_int(gs + 0x5C)
        if screenState == 0 and subState != 0 and level in (15, 16, 19, 20):
            print("lock detected (level=%d subState=%d) - capturing..." % (level, subState))
            break
        time.sleep(0.01)

    snapshots = []
    t0 = time.time()
    while time.time() - t0 < CAPTURE_SECONDS:
        try:
            data = pm.read_bytes(renderer, SCAN_SIZE)
        except Exception:
            break
        snapshots.append((time.time() - t0, data))
        time.sleep(POLL_INTERVAL)

    print("captured %d snapshots over %.2fs" % (len(snapshots), snapshots[-1][0] if snapshots else 0))

    # Look for float32 values that change monotonically (mostly increasing
    # or mostly decreasing) across the captured window, landing in a
    # plausible fade range.
    candidates = []
    for off in range(0, SCAN_SIZE - 4, 4):
        vals = []
        for t, data in snapshots:
            v = struct.unpack_from("<f", data, off)[0]
            vals.append(v)
        if len(set(vals)) < 3:
            continue
        # plausible fade range
        if not all(-0.1 <= v <= 1.1 for v in vals):
            continue
        diffs = [vals[i+1] - vals[i] for i in range(len(vals)-1)]
        nonzero = [d for d in diffs if abs(d) > 1e-6]
        if not nonzero:
            continue
        increasing = all(d >= -1e-6 for d in nonzero)
        decreasing = all(d <= 1e-6 for d in nonzero)
        if increasing or decreasing:
            candidates.append((off, vals[0], vals[-1], "inc" if increasing else "dec"))

    print("found %d monotonic float candidates in [-0.1,1.1]:" % len(candidates))
    for off, first, last, direction in candidates[:40]:
        print("  renderer+0x%x: %.4f -> %.4f (%s)" % (off, first, last, direction))


if __name__ == "__main__":
    main()
