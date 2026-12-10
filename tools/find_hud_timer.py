import sys
import struct
import time
sys.path.insert(0, ".")
from spawn_item import connect, GLOBAL_STATE_OFFSET

pm, base = connect()
global_state = pm.read_uint(base + GLOBAL_STATE_OFFSET)

START = 0x445900
SIZE = 0x400

print("snapshotting region, wait 5s during normal gameplay (don't warp)...")
before = pm.read_bytes(global_state + START, SIZE)
t0 = time.time()
time.sleep(5.0)
after = pm.read_bytes(global_state + START, SIZE)
dt = time.time() - t0
print("actual elapsed: %.3fs" % dt)

for off in range(0, SIZE - 4, 4):
    b_i = struct.unpack_from("<i", before, off)[0]
    a_i = struct.unpack_from("<i", after, off)[0]
    b_f = struct.unpack_from("<f", before, off)[0]
    a_f = struct.unpack_from("<f", after, off)[0]
    addr = START + off

    # int candidate: frame counter at ~60fps
    if 0 < (a_i - b_i) and abs((a_i - b_i) - dt * 60) < dt * 5:
        print("INT  +0x%X: %d -> %d (delta %d, ~%.2f fps)" % (addr, b_i, a_i, a_i - b_i, (a_i - b_i) / dt))
    # float seconds candidate
    if 0 < (a_f - b_f) < 1000 and abs((a_f - b_f) - dt) < 1.0:
        print("FLT  +0x%X: %.4f -> %.4f (delta %.4f)" % (addr, b_f, a_f, a_f - b_f))

# also check doubles (8-byte aligned)
for off in range(0, SIZE - 8, 4):
    b_d = struct.unpack_from("<d", before, off)[0]
    a_d = struct.unpack_from("<d", after, off)[0]
    addr = START + off
    if 0 < (a_d - b_d) < 1000 and abs((a_d - b_d) - dt) < 1.0:
        print("DBL  +0x%X: %.4f -> %.4f (delta %.4f)" % (addr, b_d, a_d, a_d - b_d))

print("scan complete")
