"""Watches the reliable in-DLL diagnostic counters (not raw screenState,
which can be missed by polling) for changes: g_diagDoorExitBranchRuns,
g_diagDeathResets, g_endlessLevelsCompleted, g_endlessBestDepth,
g_diagLastExitingLevel, plus the native level field and screenState for
context. Run, do normal play, Ctrl+C when done.
"""
import sys
import os
import time

sys.path.insert(0, os.path.dirname(os.path.abspath(__file__)) + "/..")
from spawn_item import connect, find_pid
import overlay_inject as oi

GLOBAL_STATE_STATIC_OFFSET = 0x15446C

RVA_G_PLAYERISDEAD = 0x27ae7
RVA_G_ENDLESSMODE = 0x27af4
RVA_G_ENDLESSAREA = 0x27af8
RVA_G_ENDLESSLEVELSCOMPLETED = 0x27afc
RVA_G_ENDLESSBESTDEPTH = 0x27b00
RVA_G_DIAGDOOREXITBRANCHRUNS = 0x27b20
RVA_G_DIAGDEATHRESETS = 0x27b24
RVA_G_DIAGLASTEXITINGLEVEL = 0x27058


def main():
    pid = find_pid()
    pm, gamebase = connect()
    h_module, module_base = oi._find_dll_module(pid)

    last = None
    t0 = time.time()
    print("watching diagnostics... play normally, Ctrl+C when done")
    while True:
        gs = pm.read_int(gamebase + GLOBAL_STATE_STATIC_OFFSET)
        screenState = pm.read_int(gs + 0x58)
        level = pm.read_int(gs + 0x4405D4)

        playerIsDead = pm.read_bytes(module_base + RVA_G_PLAYERISDEAD, 1)[0]
        endlessMode = pm.read_bytes(module_base + RVA_G_ENDLESSMODE, 1)[0]
        area = pm.read_int(module_base + RVA_G_ENDLESSAREA)
        levelsCompleted = pm.read_int(module_base + RVA_G_ENDLESSLEVELSCOMPLETED)
        bestDepth = pm.read_int(module_base + RVA_G_ENDLESSBESTDEPTH + 4 * area)
        branchRuns = pm.read_int(module_base + RVA_G_DIAGDOOREXITBRANCHRUNS)
        deathResets = pm.read_int(module_base + RVA_G_DIAGDEATHRESETS)
        lastExitingLevel = pm.read_int(module_base + RVA_G_DIAGLASTEXITINGLEVEL)

        cur = (screenState, level, playerIsDead, endlessMode, area, levelsCompleted,
               bestDepth, branchRuns, deathResets, lastExitingLevel)
        if cur != last:
            t = time.time() - t0
            print("%8.3f  screenState=%-3d level=%-3d playerIsDead=%d endlessMode=%d area=%d "
                  "levelsCompleted=%-3d bestDepth=%-3d branchRuns=%-3d deathResets=%-3d lastExitingLevel=%d" % ((t,) + cur))
            last = cur
        time.sleep(0.05)


if __name__ == "__main__":
    try:
        main()
    except KeyboardInterrupt:
        pass
