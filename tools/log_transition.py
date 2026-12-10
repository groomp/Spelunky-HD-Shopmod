"""Polls live game + our own DLL's endless-mode globals at high frequency
and logs every change, to capture exactly what happens during one door
exit (screenState/subState/playerEntity/g_playerIsDead/g_endlessLevelsCompleted/
g_stableFrameCount). Run, then do ONE level exit in-game, then Ctrl+C.
"""
import sys
import os
import time

sys.path.insert(0, os.path.dirname(os.path.abspath(__file__)) + "/..")
from spawn_item import connect, find_pid
import overlay_inject as oi

GLOBAL_STATE_STATIC_OFFSET = 0x15446C

# RVAs from the current build's map file (overlay_debug.map)
RVA_G_MODE = 0x27ae0
RVA_G_PLAYERISDEAD = 0x27ae7
RVA_G_ENDLESSMODE = 0x27af4
RVA_G_ENDLESSAREA = 0x27af8
RVA_G_ENDLESSLEVELSCOMPLETED = 0x27afc
RVA_G_ENDLESSBESTDEPTH = 0x27b00
RVA_G_FRAMESSINCEDOOREXIT = 0x27058


def main():
    pid = find_pid()
    pm, gamebase = connect()
    h_module, module_base = oi._find_dll_module(pid)

    last = None
    t0 = time.time()
    print("polling... do ONE level exit now, Ctrl+C when done")
    while True:
        gs = pm.read_int(gamebase + GLOBAL_STATE_STATIC_OFFSET)
        screenState = pm.read_int(gs + 0x58)
        subState = pm.read_int(gs + 0x5C)
        level = pm.read_int(gs + 0x4405D4)
        playerEntity = pm.read_uint(gs + 0x440684)

        playerIsDead = pm.read_bytes(module_base + RVA_G_PLAYERISDEAD, 1)[0]
        endlessMode = pm.read_bytes(module_base + RVA_G_ENDLESSMODE, 1)[0]
        levelsCompleted = pm.read_int(module_base + RVA_G_ENDLESSLEVELSCOMPLETED)
        framesSinceDoorExit = pm.read_int(module_base + RVA_G_FRAMESSINCEDOOREXIT)

        cur = (screenState, subState, level, playerEntity, playerIsDead, endlessMode, levelsCompleted, framesSinceDoorExit)
        if cur != last:
            t = time.time() - t0
            print("%8.3f  screenState=%-4d subState=%-4d level=%-4d playerEntity=0x%08x playerIsDead=%d endlessMode=%d levelsCompleted=%d framesSinceDoorExit=%d" % (
                (t,) + cur))
            last = cur
        time.sleep(0.01)


if __name__ == "__main__":
    try:
        main()
    except KeyboardInterrupt:
        pass
