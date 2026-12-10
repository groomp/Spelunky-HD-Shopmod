"""Diagnostic: captures a dense trace of screenState/subState/player HP/
player entity pointer/HUD timer fields across a natural death (NOT while
boss-practice auto-warp is engaged, so the death sequence is allowed to
play out in full, un-intercepted) to find out exactly which frame the
HUD timer itself stops incrementing, and how that lines up against the
other death signals we already use (screenState==3&&entity==0, HP<=0,
screenState==30).

Usage: run this, then die once in-game WITHOUT boss-practice mode
engaged (plain Any% / practice is fine) within the capture window.
"""
import sys
import os
import time
import struct

sys.path.insert(0, os.path.dirname(os.path.abspath(__file__)) + "/..")
from spawn_item import connect

GLOBAL_STATE_STATIC_OFFSET = 0x15446C
PLAYER1_ENTITY_PTR_OFFSET = 0x440684
PLAYER_HP_OFFSET = 0x140
SCREEN_STATE_OFFSET = 0x58
SUB_STATE_OFFSET = 0x5C
TIMER1_OFFSET = 0x44594C
TIMER2_OFFSET = 0x44595C

CAPTURE_SECONDS = 8.0
POLL_INTERVAL = 0.002  # as tight as practical over a Python/pymem round trip


def main():
    pm, base = connect()
    gs = pm.read_int(base + GLOBAL_STATE_STATIC_OFFSET)
    print("globalState=0x%x" % gs)
    print("Capturing for %.1fs - die once now (NOT in boss-practice mode)..." % CAPTURE_SECONDS)

    samples = []
    t0 = time.time()
    last = None
    while time.time() - t0 < CAPTURE_SECONDS:
        t = time.time() - t0
        try:
            screenState = pm.read_int(gs + SCREEN_STATE_OFFSET)
            subState = pm.read_int(gs + SUB_STATE_OFFSET)
            playerEntity = pm.read_uint(gs + PLAYER1_ENTITY_PTR_OFFSET)
            hp = pm.read_int(playerEntity + PLAYER_HP_OFFSET) if playerEntity else None
            timer1 = pm.read_int(gs + TIMER1_OFFSET)
            timer2 = pm.read_int(gs + TIMER2_OFFSET)
        except Exception:
            time.sleep(POLL_INTERVAL)
            continue
        cur = (screenState, subState, playerEntity, hp, timer1, timer2)
        if cur != last:
            samples.append((t, cur))
            last = cur
        time.sleep(POLL_INTERVAL)

    print("captured %d distinct-state samples over %.2fs" % (len(samples), samples[-1][0] if samples else 0))
    print("%8s  %10s %9s %10s %6s %8s %8s" % ("t", "screenState", "subState", "entity", "hp", "timer1", "timer2"))
    for t, (ss, sub, ent, hp, t1, t2) in samples:
        print("%8.4f  %10d %9d %10s %6s %8d %8d" % (
            t, ss, sub, ("0x%x" % ent) if ent else "0", "-" if hp is None else hp, t1, t2))


if __name__ == "__main__":
    main()
