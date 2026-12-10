# Read-only auto-watcher: observes the user doing this ENTIRELY through
# specs.dll's own UI (its "Disable Olmec Cutscene" checkbox + its own
# "Olmec" level-select button) - not our overlay at all. Polls fast
# (10/sec) for up to 60s, logging screen_state, sub_state, level, and
# (once level==16) whether Olmec's own setup entities (0x41f/0xdf/0x3ec/
# 0x3f3) actually exist in the active entity list, every poll. This
# directly answers: does specs' real combo actually spawn him, and does
# control/camera come back faster than the normal ~12s.
import sys
import time
import pymem

sys.path.insert(0, ".")
from spawn_item import connect, GLOBAL_STATE_OFFSET

POLL_INTERVAL = 0.1
DURATION = 60.0
OLMEC_TYPES = {0x41f, 0xdf, 0x3ec, 0x3f3}

pm, base = connect()
print("watching for %ds - do this entirely through specs' own UI now" % DURATION)

t0 = time.time()
log = []
while time.time() - t0 < DURATION:
    now = time.time() - t0
    try:
        global_state = pm.read_uint(base + GLOBAL_STATE_OFFSET)
        screen_state = pm.read_int(global_state + 0x58)
        sub_state = pm.read_int(global_state + 0x5C)
        level = pm.read_int(global_state + 0x4405D4)
    except Exception:
        time.sleep(POLL_INTERVAL)
        continue

    olmec_present = None
    if level == 16:
        try:
            entity_struct_offset = pm.read_uint(global_state + 0x30)
            num_active = pm.read_uint(entity_struct_offset + 0x7810)
            ptrs_raw = pm.read_bytes(entity_struct_offset, num_active * 4)
            found = False
            for i in range(num_active):
                addr = int.from_bytes(ptrs_raw[i*4:i*4+4], "little")
                if addr == 0:
                    continue
                data = pm.read_bytes(addr + 0x8, 8)
                etype = int.from_bytes(data[4:8], "little", signed=True)
                if etype in OLMEC_TYPES:
                    found = True
                    break
            olmec_present = found
        except Exception:
            olmec_present = "err"

    log.append((now, screen_state, sub_state, level, olmec_present))
    time.sleep(POLL_INTERVAL)

print("done. %d samples" % len(log))
import pickle
with open("tools/specs_watch_log.bin", "wb") as f:
    pickle.dump(log, f)

# print a compact summary: only lines where something changed
prev = None
for row in log:
    now, screen_state, sub_state, level, olmec_present = row
    key = (screen_state, sub_state, level, olmec_present)
    if key != prev:
        print("t=%.1f screen_state=%s sub_state=%s level=%s olmec_present=%s" % (
            now, screen_state, sub_state, level, olmec_present))
        prev = key
