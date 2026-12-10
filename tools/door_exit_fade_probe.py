"""Diagnostic: captures a dense trace of screenState/subState/level/
player entity across an ORDINARY door exit (not a boss warp, not death)
to check whether the generic level-entry fade-in reveal uses the same
sub_state ("still locked/animating") field the Olmec/Yama intro cutscene
does - if so, the same two-phase burst approach (wait for screenState==0,
then wait for sub_state==0) can skip it too, for any level, not just
boss intros.

Usage: run this, then walk through a door to the next level ONCE in
Practice Mode, WITHOUT engaging a boss icon, within the capture window.
"""
import sys
import os
import time

sys.path.insert(0, os.path.dirname(os.path.abspath(__file__)) + "/..")
from spawn_item import connect

GLOBAL_STATE_STATIC_OFFSET = 0x15446C
PLAYER1_ENTITY_PTR_OFFSET = 0x440684
LEVEL_OFFSET = 0x4405D4
SCREEN_STATE_OFFSET = 0x58
SUB_STATE_OFFSET = 0x5C

WAIT_TIMEOUT_SECONDS = 600.0  # no rush - just sits and waits until it sees an actual door exit
POST_TRIGGER_SECONDS = 8.0
POLL_INTERVAL = 0.002


def main():
    pm, base = connect()
    gs = pm.read_int(base + GLOBAL_STATE_STATIC_OFFSET)
    print("globalState=0x%x" % gs)
    print("Waiting (up to %ds) for an actual door exit (screenState==11) - no rush, take your time..." % int(WAIT_TIMEOUT_SECONDS))

    t_wait0 = time.time()
    while time.time() - t_wait0 < WAIT_TIMEOUT_SECONDS:
        try:
            ss = pm.read_int(gs + SCREEN_STATE_OFFSET)
        except Exception:
            time.sleep(POLL_INTERVAL)
            continue
        if ss == 11 or ss == 3:
            break
        time.sleep(POLL_INTERVAL)
    else:
        print("timed out waiting - no door exit seen")
        return

    print("detected - capturing for %.1fs..." % POST_TRIGGER_SECONDS)
    samples = []
    t0 = time.time()
    last = None
    while time.time() - t0 < POST_TRIGGER_SECONDS:
        t = time.time() - t0
        try:
            screenState = pm.read_int(gs + SCREEN_STATE_OFFSET)
            subState = pm.read_int(gs + SUB_STATE_OFFSET)
            level = pm.read_int(gs + LEVEL_OFFSET)
            playerEntity = pm.read_uint(gs + PLAYER1_ENTITY_PTR_OFFSET)
        except Exception:
            time.sleep(POLL_INTERVAL)
            continue
        cur = (screenState, subState, level, playerEntity)
        if cur != last:
            samples.append((t, cur))
            last = cur
        time.sleep(POLL_INTERVAL)

    print("captured %d distinct-state samples over %.2fs" % (len(samples), samples[-1][0] if samples else 0))
    print("%8s  %10s %9s %6s %10s" % ("t", "screenState", "subState", "level", "entity"))
    for t, (ss, sub, lvl, ent) in samples:
        print("%8.4f  %10d %9d %6d %10s" % (t, ss, sub, lvl, ("0x%x" % ent) if ent else "0"))


if __name__ == "__main__":
    main()
