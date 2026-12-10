"""Dense camera-position trace across a death/warp-to-1-1 transition, to
see whether the residual camera movement after our fade-skip burst is
the camera smoothly panning in REAL time after control is handed back
(which a tick-burst can't speed up, same class of issue as the HUD
timer fields - see RunOlmecTransitionBurst's own comment) versus
something else. No countdown - just waits for the actual death/respawn.
"""
import sys
import os
import time

sys.path.insert(0, os.path.dirname(os.path.abspath(__file__)) + "/..")
from spawn_item import connect

GLOBAL_STATE_STATIC_OFFSET = 0x15446C
CAMERA_STATIC_OFFSET = 0x154510
PLAYER1_ENTITY_PTR_OFFSET = 0x440684
SCREEN_STATE_OFFSET = 0x58
LEVEL_OFFSET = 0x4405D4

WAIT_TIMEOUT_SECONDS = 600.0
POST_TRIGGER_SECONDS = 4.0
POLL_INTERVAL = 0.005


def main():
    pm, base = connect()
    gs = pm.read_int(base + GLOBAL_STATE_STATIC_OFFSET)
    print("globalState=0x%x" % gs)
    print("Waiting (up to %ds) for a death or End Adventure - no rush..." % int(WAIT_TIMEOUT_SECONDS))

    t_wait0 = time.time()
    triggered = False
    while time.time() - t_wait0 < WAIT_TIMEOUT_SECONDS:
        try:
            ss = pm.read_int(gs + SCREEN_STATE_OFFSET)
            level = pm.read_int(gs + LEVEL_OFFSET)
        except Exception:
            time.sleep(POLL_INTERVAL)
            continue
        if level == 1 and ss == 0:
            # Already settled back at 1-1 by the time we'd notice - still
            # capture what follows (the tail of the camera pan, if any).
            triggered = True
            break
        time.sleep(POLL_INTERVAL)

    if not triggered:
        print("timed out - no warp-to-1-1 seen")
        return

    print("level==1 detected - capturing camera for %.1fs..." % POST_TRIGGER_SECONDS)
    samples = []
    t0 = time.time()
    while time.time() - t0 < POST_TRIGGER_SECONDS:
        t = time.time() - t0
        try:
            ss = pm.read_int(gs + SCREEN_STATE_OFFSET)
            ent = pm.read_uint(gs + PLAYER1_ENTITY_PTR_OFFSET)
            cam_x = pm.read_float(base + CAMERA_STATIC_OFFSET + 0x0)
            cam_y = pm.read_float(base + CAMERA_STATIC_OFFSET + 0x4)
            ent_x = pm.read_float(ent + 0x30) if ent else None
            ent_y = pm.read_float(ent + 0x34) if ent else None
        except Exception:
            time.sleep(POLL_INTERVAL)
            continue
        samples.append((t, ss, ent, cam_x, cam_y, ent_x, ent_y))
        time.sleep(POLL_INTERVAL)

    print("captured %d samples over %.2fs" % (len(samples), samples[-1][0] if samples else 0))
    print("%8s %4s %10s %9s %9s %9s %9s" % ("t", "ss", "entity", "cam_x", "cam_y", "ent_x", "ent_y"))
    for t, ss, ent, cx, cy, ex, ey in samples:
        print("%8.3f %4d %10s %9.3f %9.3f %9s %9s" % (
            t, ss, ("0x%x" % ent) if ent else "0", cx, cy,
            ("%.3f" % ex) if ex is not None else "-",
            ("%.3f" % ey) if ey is not None else "-"))


if __name__ == "__main__":
    main()
