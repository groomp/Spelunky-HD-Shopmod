# Read-only diagnostic: scans the full active entity list for the
# specific class ids the Olmec-setup block (FUN_004bdec0 @ 0x4bdec0)
# spawns (0x41f, 0xdf, 0x3ec, 0x3f3), to check definitively (not just by
# what's visible on screen) whether they actually got created.
import sys
import pymem

sys.path.insert(0, ".")
from spawn_item import connect, GLOBAL_STATE_OFFSET

pm, base = connect()
global_state = pm.read_uint(base + GLOBAL_STATE_OFFSET)
level = pm.read_int(global_state + 0x4405D4)
screen_state = pm.read_int(global_state + 0x58)
print("level field=%d (0x%x) screen_state=%d" % (level, level, screen_state))

entity_struct_offset = pm.read_uint(global_state + 0x30)
num_active = pm.read_uint(entity_struct_offset + 0x7810)
ptrs_raw = pm.read_bytes(entity_struct_offset, num_active * 4)

target_types = {0x41f: "olmec-block-1(0x41f)", 0xdf: "olmec-block-2(0xdf)",
                0x3ec: "olmec-piece(0x3ec)", 0x3f3: "olmec-piece-2(0x3f3)"}
found = []
type_counts = {}
for i in range(num_active):
    addr = int.from_bytes(ptrs_raw[i*4:i*4+4], "little")
    if addr == 0:
        continue
    try:
        data = pm.read_bytes(addr + 0x8, 8)
    except Exception:
        continue
    kind = int.from_bytes(data[0:4], "little", signed=True)
    etype = int.from_bytes(data[4:8], "little", signed=True)
    type_counts[etype] = type_counts.get(etype, 0) + 1
    if etype in target_types:
        found.append((addr, etype, kind))
        print("FOUND %s kind=%d at 0x%X" % (target_types[etype], kind, addr))

print("total active entities:", num_active)
if not found:
    print("NONE of the Olmec-setup entity types found anywhere in the active entity list.")
    # show the most common entity types present, for context
    top = sorted(type_counts.items(), key=lambda kv: -kv[1])[:15]
    print("most common entity types present:", top)
