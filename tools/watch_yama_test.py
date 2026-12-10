import sys
import time
sys.path.insert(0, ".")
from spawn_item import connect, GLOBAL_STATE_OFFSET

pm, base = connect()
PLAYER1_STATS_OFFSET = 0x440694
STATS_HELD_ITEM_OFFSET = 0x88

print("watching for 30s - click Yama now")
t0 = time.time()
log = []
while time.time() - t0 < 30.0:
    now = time.time() - t0
    try:
        global_state = pm.read_uint(base + GLOBAL_STATE_OFFSET)
        screen_state = pm.read_int(global_state + 0x58)
        sub_state = pm.read_int(global_state + 0x5C)
        level = pm.read_int(global_state + 0x4405D4)
        held_item = pm.read_int(global_state + PLAYER1_STATS_OFFSET + STATS_HELD_ITEM_OFFSET)
        timer = pm.read_float(global_state + 0x44594C)
    except Exception:
        time.sleep(0.05)
        continue
    log.append((now, screen_state, sub_state, level, held_item, timer))
    time.sleep(0.05)

print("done")
prev = None
for row in log:
    now, screen_state, sub_state, level, held_item, timer = row
    key = (screen_state, sub_state, level, held_item)
    if key != prev:
        print("t=%.2f screen_state=%s sub_state=%s level=%s held_item=%s timer=%.3f" % row)
        prev = key
