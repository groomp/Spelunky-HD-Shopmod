"""Long-running passive logger: records every distinct (screenState,
subState, entity-nonnull) change for several minutes of normal play, no
trigger needed - just let it run in the background while playing
normally. Used to check whether sub_state ever reads nonzero while
screenState==3 WITHOUT an actual door exit following (i.e. just standing
near a door) - if it never does, sub_state!=0 is a safe signal to also
fast-forward the pre-tally door-walk-in window.
"""
import sys
import os
import time

sys.path.insert(0, os.path.dirname(os.path.abspath(__file__)) + "/..")
from spawn_item import connect

GLOBAL_STATE_STATIC_OFFSET = 0x15446C
PLAYER1_ENTITY_PTR_OFFSET = 0x440684
SCREEN_STATE_OFFSET = 0x58
SUB_STATE_OFFSET = 0x5C

RUN_SECONDS = 240.0
POLL_INTERVAL = 0.01


def main():
    pm, base = connect()
    gs = pm.read_int(base + GLOBAL_STATE_STATIC_OFFSET)
    print("globalState=0x%x" % gs)
    print("Logging passively for %ds - just play normally." % int(RUN_SECONDS))

    t0 = time.time()
    last = None
    samples = []
    while time.time() - t0 < RUN_SECONDS:
        t = time.time() - t0
        try:
            ss = pm.read_int(gs + SCREEN_STATE_OFFSET)
            sub = pm.read_int(gs + SUB_STATE_OFFSET)
            ent = pm.read_uint(gs + PLAYER1_ENTITY_PTR_OFFSET)
        except Exception:
            time.sleep(POLL_INTERVAL)
            continue
        cur = (ss, sub, ent != 0)
        if cur != last:
            samples.append((t, cur))
            last = cur
        time.sleep(POLL_INTERVAL)

    print("logged %d distinct-state samples over %.1fs" % (len(samples), samples[-1][0] if samples else 0))
    print("%8s  %10s %9s %6s" % ("t", "screenState", "subState", "entAlive"))
    for t, (ss, sub, entAlive) in samples:
        print("%8.3f  %10d %9d %6s" % (t, ss, sub, entAlive))

    # Flag any screenState==3 sample where sub_state==0 - would mean the
    # near-door (not exiting) case CAN have sub_state==0 while ss==3,
    # which on its own doesn't prove sub_state!=0 is unsafe, but a
    # screenState==3 run that STAYS at sub_state==0 for a while (rather
    # than quickly flipping nonzero then clearing) would be the real
    # red flag - print raw data above either way for manual inspection.
    ss3_samples = [(t, s) for t, s in samples if s[0] == 3]
    print("\nscreenState==3 samples: %d" % len(ss3_samples))
    for t, (ss, sub, entAlive) in ss3_samples:
        print("  t=%.3f sub_state=%d entityAlive=%s" % (t, sub, entAlive))


if __name__ == "__main__":
    main()
