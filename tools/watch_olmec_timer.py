import sys
import time
sys.path.insert(0, ".")
from spawn_item import connect, GLOBAL_STATE_OFFSET

pm, base = connect()
print("watching timer fields for 30s - go ahead and test Olmec now")
t0 = time.time()
log = []
while time.time() - t0 < 30.0:
    now = time.time() - t0
    try:
        global_state = pm.read_uint(base + GLOBAL_STATE_OFFSET)
        sub_state = pm.read_int(global_state + 0x5C)
        f944 = pm.read_int(global_state + 0x445944)
        f948 = pm.read_double(global_state + 0x445948)
    except Exception:
        time.sleep(0.05)
        continue
    log.append((now, sub_state, f944, f948))
    time.sleep(0.05)

print("done")
prev = None
for row in log:
    now, sub_state, f944, f948 = row
    key = (sub_state, f944)
    if key != prev:
        print("t=%.2f sub_state=%s 0x445944=%s 0x445948=%.4f" % row)
        prev = key
