"""Broadest fade scan: flags any int32/float32 value that is CHANGING
during the first ~2.5s after lock-clear, then goes FLAT (constant) for
the last second of the capture - no monotonicity assumption, so an
eased/overshooting fade curve would still match. Scans global_state and
renderer, both as int32 and float32.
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
SETTLE_WINDOW = 1.0  # last N seconds must be flat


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
        if not snaps:
            return
        total_t = snaps[-1][0]
        settle_start = total_t - SETTLE_WINDOW
        candidates_i = []
        candidates_f = []
        for off in range(0, SCAN_SIZE - 4, 4):
            ivals = [struct.unpack_from("<i", data, off)[0] for t, data in snaps]
            fvals = [struct.unpack_from("<f", data, off)[0] for t, data in snaps]

            early = [v for (t, _), v in zip(snaps, ivals) if t < settle_start]
            late = [v for (t, _), v in zip(snaps, ivals) if t >= settle_start]
            if early and late and len(set(early)) >= 5 and len(set(late)) == 1:
                if max(abs(v) for v in early + late) < 1000000:
                    candidates_i.append((off, early[0], late[0], len(set(early))))

            fearly = [v for (t, _), v in zip(snaps, fvals) if t < settle_start]
            flate = [v for (t, _), v in zip(snaps, fvals) if t >= settle_start]
            if fearly and flate and len(set(fearly)) >= 5 and len(set(flate)) == 1:
                if all(abs(v) < 1e6 for v in fearly + flate):
                    candidates_f.append((off, fearly[0], flate[0], len(set(fearly))))

        print("%s: %d int candidates (changing-then-flat):" % (label, len(candidates_i)))
        for off, first, last, n in candidates_i[:40]:
            print("  +0x%x: %d -> %d (%d distinct early values)" % (off, first, last, n))
        print("%s: %d float candidates (changing-then-flat):" % (label, len(candidates_f)))
        for off, first, last, n in candidates_f[:40]:
            print("  +0x%x: %.4f -> %.4f (%d distinct early values)" % (off, first, last, n))

    analyze("global_state", gs_snaps)
    analyze("renderer", rend_snaps)


if __name__ == "__main__":
    main()
