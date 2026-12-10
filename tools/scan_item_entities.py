# Read-only diagnostic: scans the live entity list for jetpack(522)/
# compass(509)/teleporter(519) entities, and reports their position
# relative to the player, plus the player's own "holding" fields.
import sys
import struct
import pymem

sys.path.insert(0, ".")
from spawn_item import connect, find_player_pos, GLOBAL_STATE_OFFSET

PLAYER1_ENTITY_PTR_OFFSET = 0x440684
PLAYER1_STATS_OFFSET = 0x440694

pm, base = connect()
player_addr, px, py = find_player_pos(pm, base)
print("player entity 0x%X pos=(%.2f,%.2f)" % (player_addr, px, py))

global_state = pm.read_uint(base + GLOBAL_STATE_OFFSET)
p1_entity = pm.read_uint(global_state + PLAYER1_ENTITY_PTR_OFFSET)
print("player1 ptr field: 0x%X (matches scanned player: %s)" % (p1_entity, p1_entity == player_addr))

bombs = pm.read_int(global_state + PLAYER1_STATS_OFFSET + 0x10)
ropes = pm.read_int(global_state + PLAYER1_STATS_OFFSET + 0x14)
held_item = pm.read_int(global_state + PLAYER1_STATS_OFFSET + 0x88)
held_meta = pm.read_int(global_state + PLAYER1_STATS_OFFSET + 0x8c)
print("bombs=%d ropes=%d held_item=%d held_meta=%d" % (bombs, ropes, held_item, held_meta))

entity_struct_offset = pm.read_uint(global_state + 0x30)
num_active = pm.read_uint(entity_struct_offset + 0x7810)
ptrs_raw = pm.read_bytes(entity_struct_offset, num_active * 4)
target_types = {522: "jetpack", 509: "compass", 519: "teleporter"}
found = []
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
    if etype in target_types:
        x, y = struct.unpack("<ff", pm.read_bytes(addr + 0x30, 8))
        # a handful of plausible "owner"/"holder" fields to eyeball
        extra = pm.read_bytes(addr + 0x38, 0x20)
        found.append((addr, kind, etype, x, y))
        print("FOUND %s (type=%d kind=%d) at 0x%X pos=(%.2f,%.2f) dist_from_player=(%.2f,%.2f)" % (
            target_types[etype], etype, kind, addr, x, y, x - px, y - py))

if not found:
    print("NO jetpack/compass/teleporter entities found in the active entity list at all.")
