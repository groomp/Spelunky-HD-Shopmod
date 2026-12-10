# Read-only auto-watcher: runs continuously, polling fast (10/sec), and
# the instant it sees screen_state leave Running(0), switches into dense
# capture mode for the next ~20 real seconds (covering the whole Olmec
# intro + the moment control returns), then stops on its own. No manual
# click-timing coordination needed - click Olmec anytime while this runs.
import sys
import time
import pickle
import pymem

sys.path.insert(0, ".")
from spawn_item import connect, GLOBAL_STATE_OFFSET

CAMERA_PTR_OFFSET = 0x154510
GS_WINDOW = 0x300
CAM_WINDOW = 0x80
PLAYER_WINDOW = 0x200
POLL_INTERVAL = 0.1
CAPTURE_SECONDS_AFTER_TRIGGER = 20.0
MAX_WAIT_SECONDS = 90.0

pm, base = connect()
print("watching... click Olmec (or trigger any warp) anytime in the next %ds" % MAX_WAIT_SECONDS)

snapshots = []
triggered = False
trigger_t = None
t_start = time.time()

while True:
    now = time.time()
    if not triggered and (now - t_start) > MAX_WAIT_SECONDS:
        print("timed out waiting for a transition - nothing detected")
        break

    try:
        global_state = pm.read_uint(base + GLOBAL_STATE_OFFSET)
        gs_blob = pm.read_bytes(global_state, GS_WINDOW)
    except Exception:
        global_state = 0
        gs_blob = b""
    screen_state = int.from_bytes(gs_blob[0x58:0x5c], "little", signed=True) if len(gs_blob) >= 0x5c else -1

    try:
        camera_obj = pm.read_uint(base + CAMERA_PTR_OFFSET)
        cam_blob = pm.read_bytes(camera_obj, CAM_WINDOW) if camera_obj else b""
    except Exception:
        cam_blob = b""

    try:
        player_entity = pm.read_uint(global_state + 0x440684) if global_state else 0
        player_blob = pm.read_bytes(player_entity, PLAYER_WINDOW) if player_entity else b""
    except Exception:
        player_blob = b""

    try:
        level = pm.read_int(global_state + 0x4405D4) if global_state else None
    except Exception:
        level = None

    snapshots.append((now - t_start, gs_blob, cam_blob, player_blob, screen_state, level))

    if not triggered and screen_state != 0:
        triggered = True
        trigger_t = now
        print("TRIGGERED at t=%.2fs (screen_state=%d, level=%s) - capturing for %ds more" % (
            now - t_start, screen_state, level, CAPTURE_SECONDS_AFTER_TRIGGER))

    if triggered and (now - trigger_t) > CAPTURE_SECONDS_AFTER_TRIGGER:
        print("capture window complete")
        break

    time.sleep(POLL_INTERVAL)

with open("tools/olmec_watch_snapshots.bin", "wb") as f:
    pickle.dump(snapshots, f)
print("saved %d snapshots" % len(snapshots))
print("screen_state sequence:", [s[4] for s in snapshots])
print("level sequence (every 10th):", [s[5] for s in snapshots[::10]])
