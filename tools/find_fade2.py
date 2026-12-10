"""Looks for a 'write once, then frozen' timestamp-like value (not a
smoothly-changing one) that gets set right when the boss lock starts,
across BOTH global_state and the renderer object. Captures a baseline
BEFORE the lock (continuously rolling), then compares against snapshots
after lock-detection to find addresses that changed exactly once and
then held steady.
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


def snap(pm, addr, size):
    try:
        return pm.read_bytes(addr, size)
    except Exception:
        return None


def main():
    pm, base = connect()
    gs = pm.read_int(base + GLOBAL_STATE_STATIC_OFFSET)
    renderer = pm.read_uint(gs + 0x4C)
    print("globalState=0x%x renderer=0x%x" % (gs, renderer))

    print("waiting for boss lock to start (polling baseline continuously)...")
    baseline_gs = None
    baseline_rend = None
    while True:
        screenState = pm.read_int(gs + 0x58)
        level = pm.read_int(gs + 0x4405D4)
        subState = pm.read_int(gs + 0x5C)
        if screenState == 0 and subState != 0 and level in (15, 16, 19, 20):
            print("lock detected (level=%d subState=%d) - capturing..." % (level, subState))
            break
        baseline_gs = snap(pm, gs, SCAN_SIZE)
        baseline_rend = snap(pm, renderer, SCAN_SIZE)
        time.sleep(0.01)

    gs_snaps = []
    rend_snaps = []
    t0 = time.time()
    while time.time() - t0 < CAPTURE_SECONDS:
        g = snap(pm, gs, SCAN_SIZE)
        r = snap(pm, renderer, SCAN_SIZE)
        if g is None or r is None:
            break
        gs_snaps.append((time.time() - t0, g))
        rend_snaps.append((time.time() - t0, r))
        time.sleep(POLL_INTERVAL)

    print("captured %d snapshots over %.2fs" % (len(gs_snaps), gs_snaps[-1][0] if gs_snaps else 0))

    def find_write_once(label, baseline, snaps):
        if baseline is None or not snaps:
            return []
        candidates = []
        for off in range(0, SCAN_SIZE - 4, 4):
            base_val = struct.unpack_from("<I", baseline, off)[0]
            vals = [struct.unpack_from("<I", data, off)[0] for t, data in snaps]
            if all(v == base_val for v in vals):
                continue  # never changed at all
            # changed at some point - check it settles to ONE new value and stays there
            changed_vals = set(vals) - {base_val}
            if len(changed_vals) != 1:
                continue  # changed more than once, or flickers - not a simple write-once
            new_val = changed_vals.pop()
            # must look timestamp-like: a largeish positive dword (not a tiny flag/counter)
            if new_val < 1000:
                continue
            candidates.append((off, base_val, new_val))
        print("%s: %d write-once-then-frozen dword candidates:" % (label, len(candidates)))
        for off, b, n in candidates[:40]:
            print("  +0x%x: %d -> %d" % (off, b, n))
        return candidates

    find_write_once("global_state", baseline_gs, gs_snaps)
    find_write_once("renderer", baseline_rend, rend_snaps)


if __name__ == "__main__":
    main()
