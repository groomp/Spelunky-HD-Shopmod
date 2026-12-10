# Finds our own injected DLL's g_lastSpawnEntityResult static variable by
# scanning its module memory for the 0xDEADBEEF sentinel it's initialized
# to, then reads the CURRENT value (whatever CallSpawnEntity last wrote).
import sys
sys.path.insert(0, ".")
import overlay_inject as oi
import ctypes

PID = int(sys.argv[1])
K32 = ctypes.windll.kernel32
K32.OpenProcess.restype = ctypes.c_void_p
h = K32.OpenProcess(0x1F0FFF, False, PID)

h_module, module_base = oi._find_dll_module(PID)
if module_base is None:
    print("overlay DLL not found in process")
    sys.exit(1)
print("overlay DLL base: 0x%x" % module_base)

# scan in smaller chunks (big single reads cross unmapped pages and fail
# with ERROR_PARTIAL_COPY) - try progressively smaller chunk sizes until
# one works, then keep scanning forward with that size.
SCAN_SIZE = 0x100000
needle = b"\xEF\xBE\xAD\xDE"
CHUNK = 0x2000
addr = None
off = 0
while off < SCAN_SIZE:
    try:
        chunk = oi._read_process_memory(h, module_base + off, CHUNK)
    except Exception:
        off += CHUNK
        continue
    idx = chunk.find(needle)
    if idx != -1:
        addr = module_base + off + idx
        break
    off += CHUNK

if addr is None:
    print("sentinel 0xDEADBEEF not found in first 0x%x bytes" % SCAN_SIZE)
    sys.exit(1)
print("found g_lastSpawnEntityResult at 0x%x (still sentinel - never written yet)" % addr)

# save address for reuse
with open("tools/debug_var_addr.txt", "w") as f:
    f.write(str(addr))
