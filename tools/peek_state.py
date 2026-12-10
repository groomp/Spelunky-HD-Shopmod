# Read-only diagnostic: dumps the live screen_state and level fields
# from the running Spelunky process, to see exactly what state the
# death-warp left it in. Does not write anything.
import ctypes
import ctypes.wintypes as w
import sys

sys.path.insert(0, ".")
import overlay_inject as oi

PID = int(sys.argv[1]) if len(sys.argv) > 1 else None
if PID is None:
    print("usage: peek_state.py <pid>")
    sys.exit(1)

K32 = ctypes.windll.kernel32
K32.OpenProcess.restype = ctypes.c_void_p

GLOBAL_STATE_STATIC_OFFSET = 0x15446C

h_process = K32.OpenProcess(0x1F0FFF, False, PID)
if not h_process:
    print("OpenProcess failed", ctypes.GetLastError())
    sys.exit(1)

# find Spelunky.exe module base (not our overlay dll)
snap = oi.K32.CreateToolhelp32Snapshot(oi.TH32CS_SNAPMODULE | oi.TH32CS_SNAPMODULE32, PID)
entry = oi.MODULEENTRY32()
entry.dwSize = ctypes.sizeof(oi.MODULEENTRY32)
module_base = None
if oi.K32.Module32First(snap, ctypes.byref(entry)):
    while True:
        name = entry.szModule.decode(errors="ignore").lower()
        if name == "spelunky.exe":
            module_base = ctypes.cast(entry.modBaseAddr, ctypes.c_void_p).value
            break
        if not oi.K32.Module32Next(snap, ctypes.byref(entry)):
            break
oi.K32.CloseHandle(snap)

if module_base is None:
    print("couldn't find Spelunky.exe module")
    sys.exit(1)

global_state_bytes = oi._read_process_memory(h_process, module_base + GLOBAL_STATE_STATIC_OFFSET, 4)
global_state = int.from_bytes(global_state_bytes, "little")
print("module_base=0x%x global_state=0x%x" % (module_base, global_state))

if global_state:
    def read_i32(off):
        b = oi._read_process_memory(h_process, global_state + off, 4)
        return int.from_bytes(b, "little", signed=True)

    print("screen_state      (+0x58)    =", read_i32(0x58))
    print("sub_state         (+0x5c)    =", read_i32(0x5C))
    print("+0x54                        =", read_i32(0x54))
    print("+0xC0                        =", read_i32(0xC0))
    print("level field       (+0x4405d4)=", read_i32(0x4405D4))
    print("+0x445be0                    =", read_i32(0x445BE0))

K32.CloseHandle(h_process)
