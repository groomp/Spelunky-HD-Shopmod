"""Polls tightly and auto-screenshots the instant screenState becomes 3 or
30 (and again a moment later), so we get undeniable visual proof of what's
actually on screen - no more arguing about memory values alone.
"""
import sys
import os
import time
import subprocess

sys.path.insert(0, os.path.dirname(os.path.abspath(__file__)) + "/..")
from spawn_item import connect, find_pid
import overlay_inject as oi

GLOBAL_STATE_STATIC_OFFSET = 0x15446C
SCREENSHOT_SCRIPT = os.path.join(os.path.dirname(os.path.abspath(__file__)), "screenshot_game.py")


def main():
    pid = find_pid()
    pm, gamebase = connect()
    h_module, module_base = oi._find_dll_module(pid)

    last_screenstate = None
    shot_count = 0
    t0 = time.time()
    print("watching for screenState 3/30... play normally")
    while True:
        gs = pm.read_int(gamebase + GLOBAL_STATE_STATIC_OFFSET)
        screenState = pm.read_int(gs + 0x58)
        level = pm.read_int(gs + 0x4405D4)
        playerIsDead = pm.read_bytes(module_base + 0x27ae7, 1)[0]
        levelsCompleted = pm.read_int(module_base + 0x27afc)
        branchRuns = pm.read_int(module_base + 0x27b20)
        deathResets = pm.read_int(module_base + 0x27b24)

        if screenState != last_screenstate:
            t = time.time() - t0
            print("%7.3f screenState=%d level=%d playerIsDead=%d levelsCompleted=%d branchRuns=%d deathResets=%d" % (
                t, screenState, level, playerIsDead, levelsCompleted, branchRuns, deathResets))
            if screenState in (3, 30, 11):
                shot_count += 1
                fname = "auto_shot_%d_screenState%d_t%.3f.bmp" % (shot_count, screenState, t)
                path = os.path.join(os.path.dirname(os.path.abspath(__file__)), fname)
                subprocess.run([sys.executable, SCREENSHOT_SCRIPT, path], capture_output=True)
                print("  -> saved %s" % fname)
            last_screenstate = screenState
        time.sleep(0.005)


if __name__ == "__main__":
    try:
        main()
    except KeyboardInterrupt:
        pass
