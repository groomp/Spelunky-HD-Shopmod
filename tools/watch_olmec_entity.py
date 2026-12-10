# Read-only auto-watcher, take 2: this time tracks Olmec's OWN entity
# (type 0x41f, found earlier via scan_olmec_entities.py) directly, polling
# its first 0x200 bytes every 0.1s once it appears, for ~20s - looking for
# an internal "intro/wake-up timer" independent of global_state/camera,
# since neither showed anything monotonic during the confirmed ~12.8s
# lock window.
import sys
import time
import pickle
import pymem

sys.path.insert(0, ".")
from spawn_item import connect, GLOBAL_STATE_OFFSET

ENTITY_WINDOW = 0x200
POLL_INTERVAL = 0.1
CAPTURE_SECONDS_AFTER_FOUND = 20.0
MAX_WAIT_SECONDS = 90.0
OLMEC_TYPE = 0x41f

pm, base = connect()
print("watching for Olmec's entity (type 0x%x) to appear... click/die to Olmec anytime in the next %ds" % (OLMEC_TYPE, MAX_WAIT_SECONDS))

snapshots = []
found = False
found_t = None
t_start = time.time()
olmec_addr = None

while True:
    now = time.time()
    if not found and (now - t_start) > MAX_WAIT_SECONDS:
        print("timed out - Olmec's entity never appeared")
        break

    try:
        global_state = pm.read_uint(base + GLOBAL_STATE_OFFSET)
        entity_struct_offset = pm.read_uint(global_state + 0x30)
        num_active = pm.read_uint(entity_struct_offset + 0x7810)
        ptrs_raw = pm.read_bytes(entity_struct_offset, num_active * 4)
    except Exception:
        time.sleep(POLL_INTERVAL)
        continue

    if not found:
        for i in range(num_active):
            addr = int.from_bytes(ptrs_raw[i*4:i*4+4], "little")
            if addr == 0:
                continue
            try:
                data = pm.read_bytes(addr + 0x8, 8)
            except Exception:
                continue
            etype = int.from_bytes(data[4:8], "little", signed=True)
            if etype == OLMEC_TYPE:
                olmec_addr = addr
                found = True
                found_t = now
                print("FOUND Olmec entity at 0x%X at t=%.2fs - capturing for %ds" % (addr, now - t_start, CAPTURE_SECONDS_AFTER_FOUND))
                break

    if found:
        try:
            blob = pm.read_bytes(olmec_addr, ENTITY_WINDOW)
        except Exception:
            blob = b""
        snapshots.append((now - found_t, blob))
        if (now - found_t) > CAPTURE_SECONDS_AFTER_FOUND:
            print("capture window complete")
            break

    time.sleep(POLL_INTERVAL)

with open("tools/olmec_entity_snapshots.bin", "wb") as f:
    pickle.dump(snapshots, f)
print("saved %d snapshots" % len(snapshots))
