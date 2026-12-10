import ctypes
import ctypes.wintypes as w
import struct
import sys
sys.path.insert(0, '..')
from spawn_item import connect, GLOBAL_STATE_OFFSET

K32 = ctypes.windll.kernel32
MEM_COMMIT = 0x1000
MEM_RESERVE = 0x2000
PAGE_EXECUTE_READWRITE = 0x40
MEM_RELEASE = 0x8000
WARP_FN_RVA = 0x64EE0

K32.VirtualAllocEx.argtypes = [w.HANDLE, ctypes.c_void_p, ctypes.c_size_t, w.DWORD, w.DWORD]
K32.VirtualAllocEx.restype = ctypes.c_void_p
K32.VirtualFreeEx.argtypes = [w.HANDLE, ctypes.c_void_p, ctypes.c_size_t, w.DWORD]
K32.CreateRemoteThread.argtypes = [w.HANDLE, ctypes.c_void_p, ctypes.c_size_t, ctypes.c_void_p, ctypes.c_void_p, w.DWORD, ctypes.c_void_p]
K32.CreateRemoteThread.restype = w.HANDLE
K32.WaitForSingleObject.argtypes = [w.HANDLE, w.DWORD]

pm, base = connect()
gs = pm.read_uint(base + GLOBAL_STATE_OFFSET)
print('before: screen_state', pm.read_int(gs+0x58), 'level', pm.read_int(gs+0x4405D4))

warp_addr = base + WARP_FN_RVA
code = b"\xBE" + struct.pack("<I", gs)
code += b"\xB8" + struct.pack("<I", warp_addr)
code += b"\xFF\xD0"
code += b"\xC3"
remote_mem = K32.VirtualAllocEx(pm.process_handle, None, 0x1000, MEM_COMMIT | MEM_RESERVE, PAGE_EXECUTE_READWRITE)
pm.write_bytes(remote_mem, code, len(code))
hthread = K32.CreateRemoteThread(pm.process_handle, None, 0, remote_mem, None, 0, None)
K32.WaitForSingleObject(hthread, 5000)
K32.CloseHandle(hthread)
K32.VirtualFreeEx(pm.process_handle, remote_mem, 0, MEM_RELEASE)

pm.write_int(gs+0x4405D4, 0)  # force level to 1-1 (Mines start)
pm.write_int(gs+0x58, 1)  # screen_state = Loading1

print('after: screen_state', pm.read_int(gs+0x58), 'level', pm.read_int(gs+0x4405D4))
