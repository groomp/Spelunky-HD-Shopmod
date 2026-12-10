# Read-only diagnostic: polls a wide range of global_state memory (plus
# the camera object specs.dll resolves at moduleBase+0x154510) every
# ~0.5s for ~15s, to find whatever field drives Olmec's ~12s control-lock
# by diffing snapshots afterward - a real timer will show a smooth,
# monotonic change across most samples, unlike normal gameplay noise.
import sys
import time
import pymem

sys.path.insert(0, ".")
from spawn_item import connect, GLOBAL_STATE_OFFSET

CAMERA_PTR_OFFSET = 0x154510
WINDOW_SIZE = 0x300  # bytes of global_state to sample, from offset 0
CAMERA_WINDOW = 0x40

pm, base = connect()

snapshots = []
t0 = time.time()
DURATION = 15.0
INTERVAL = 0.5

while time.time() - t0 < DURATION:
    ts = time.time() - t0
    try:
        global_state = pm.read_uint(base + GLOBAL_STATE_OFFSET)
        gs_blob = pm.read_bytes(global_state, WINDOW_SIZE)
    except Exception:
        global_state = 0
        gs_blob = b""
    try:
        camera_obj = pm.read_uint(base + CAMERA_PTR_OFFSET)
        cam_blob = pm.read_bytes(camera_obj, CAMERA_WINDOW) if camera_obj else b""
    except Exception:
        camera_obj = 0
        cam_blob = b""
    screen_state = int.from_bytes(gs_blob[0x58:0x5c], "little", signed=True) if len(gs_blob) >= 0x5c else -1
    snapshots.append((ts, gs_blob, cam_blob, screen_state))
    time.sleep(INTERVAL)

out_path = "tools/olmec_lock_snapshots.bin"
with open(out_path, "wb") as f:
    import pickle
    pickle.dump(snapshots, f)
print("saved %d snapshots to %s" % (len(snapshots), out_path))
print("screen_state over time:", [s[3] for s in snapshots])
