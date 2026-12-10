import sys
import time
sys.path.insert(0, ".")
from spawn_item import connect, GLOBAL_STATE_OFFSET
from overlay_state import PanelStateReader

pm, base = connect()
r = PanelStateReader()
print("watching at high frequency for 60s")
t0 = time.time()
log = []
while time.time() - t0 < 60.0:
    now = time.time() - t0
    try:
        global_state = pm.read_uint(base + GLOBAL_STATE_OFFSET)
        screen_state = pm.read_int(global_state + 0x58)
        sub_state = pm.read_int(global_state + 0x5C)
        level = pm.read_int(global_state + 0x4405D4)
        player_entity = pm.read_uint(global_state + 0x440684)
        diag = r.debug_last_spawn_result()
    except Exception as e:
        log.append((now, "READ_FAIL", str(e)))
        time.sleep(0.02)
        continue
    log.append((now, screen_state, sub_state, level, player_entity, diag))
    time.sleep(0.02)

print("done. %d samples" % len(log))
prev = None
for row in log:
    if row[1] == "READ_FAIL":
        print("t=%.2f READ_FAIL %s" % (row[0], row[2]))
        prev = None
        continue
    now, screen_state, sub_state, level, player_entity, diag = row
    key = (screen_state, sub_state, level, player_entity, diag)
    if key != prev:
        print("t=%.2f screen_state=%s sub_state=%s level=%s player_entity=%s diag=%s" % (
            now, screen_state, sub_state, level, hex(player_entity), diag))
        prev = key
