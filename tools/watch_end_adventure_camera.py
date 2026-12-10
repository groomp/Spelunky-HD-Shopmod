import sys
import time
sys.path.insert(0, ".")
from spawn_item import connect, GLOBAL_STATE_OFFSET

CAMERA_STATIC_OFFSET = 0x154510

pm, base = connect()
print("watching for 90s - end the adventure now, then once settled, click Olmec")
t0 = time.time()
log = []
while time.time() - t0 < 90.0:
    now = time.time() - t0
    try:
        global_state = pm.read_uint(base + GLOBAL_STATE_OFFSET)
        screen_state = pm.read_int(global_state + 0x58)
        sub_state = pm.read_int(global_state + 0x5C)
        level = pm.read_int(global_state + 0x4405D4)
        player_entity = pm.read_uint(global_state + 0x440684)
        cam_x = pm.read_float(base + CAMERA_STATIC_OFFSET + 0x0)
        cam_y = pm.read_float(base + CAMERA_STATIC_OFFSET + 0x4)
        cam_8 = pm.read_float(base + CAMERA_STATIC_OFFSET + 0x8)
        cam_14 = pm.read_float(base + CAMERA_STATIC_OFFSET + 0x14)
    except Exception as e:
        log.append((now, "READ_FAIL", str(e)))
        time.sleep(0.05)
        continue
    log.append((now, screen_state, sub_state, level, player_entity, cam_x, cam_y, cam_8, cam_14))
    time.sleep(0.05)

print("done. %d samples" % len(log))
prev = None
for row in log:
    if row[1] == "READ_FAIL":
        print("t=%.2f READ_FAIL %s" % (row[0], row[2]))
        prev = None
        continue
    now, screen_state, sub_state, level, player_entity, cam_x, cam_y, cam_8, cam_14 = row
    key = (screen_state, sub_state, level, player_entity)
    if key != prev:
        print("t=%.2f screen_state=%s sub_state=%s level=%s player_entity=%s cam=(%.2f,%.2f,%.2f,%.2f)" % (
            now, screen_state, sub_state, level, hex(player_entity), cam_x, cam_y, cam_8, cam_14))
        prev = key
