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
INNER_WARP_FN_RVA = 0x64EE0
OUTER_WARP_FN_RVA = 0x649E0
RESET_FLAGS_FN_RVA = 0x9DD0

K32.VirtualAllocEx.argtypes = [w.HANDLE, ctypes.c_void_p, ctypes.c_size_t, w.DWORD, w.DWORD]
K32.VirtualAllocEx.restype = ctypes.c_void_p
K32.VirtualFreeEx.argtypes = [w.HANDLE, ctypes.c_void_p, ctypes.c_size_t, w.DWORD]
K32.CreateRemoteThread.argtypes = [w.HANDLE, ctypes.c_void_p, ctypes.c_size_t, ctypes.c_void_p, ctypes.c_void_p, w.DWORD, ctypes.c_void_p]
K32.CreateRemoteThread.restype = w.HANDLE
K32.WaitForSingleObject.argtypes = [w.HANDLE, w.DWORD]

pm, base = connect()
gs = pm.read_uint(base + GLOBAL_STATE_OFFSET)
print('before: screen_state', pm.read_int(gs+0x58), 'level', pm.read_int(gs+0x4405D4))

reset_addr = base + RESET_FLAGS_FN_RVA
outer_addr = base + OUTER_WARP_FN_RVA
inner_addr = base + INNER_WARP_FN_RVA

code = b""
code += b"\xB8" + struct.pack("<I", gs)          # mov eax, gs
code += b"\xB9" + struct.pack("<I", reset_addr)  # mov ecx, reset_addr
code += b"\xFF\xD1"                               # call ecx

code += b"\xB8" + struct.pack("<I", gs)          # mov eax, gs
code += b"\x6A\x00"                               # push 0
code += b"\xB9" + struct.pack("<I", outer_addr)  # mov ecx, outer_addr
code += b"\xFF\xD1"                               # call ecx

code += b"\xBE" + struct.pack("<I", gs)          # mov esi, gs
code += b"\xB8" + struct.pack("<I", inner_addr)  # mov eax, inner_addr
code += b"\xFF\xD0"                               # call eax

code += b"\xC3"                                   # ret

remote_mem = K32.VirtualAllocEx(pm.process_handle, None, 0x1000, MEM_COMMIT | MEM_RESERVE, PAGE_EXECUTE_READWRITE)
pm.write_bytes(remote_mem, code, len(code))

pm.write_int(gs+0x58, 1)
pm.write_int(gs+0x5C, 0)
pm.write_int(gs+0x54, 0x16)

hthread = K32.CreateRemoteThread(pm.process_handle, None, 0, remote_mem, None, 0, None)
K32.WaitForSingleObject(hthread, 5000)
K32.CloseHandle(hthread)
K32.VirtualFreeEx(pm.process_handle, remote_mem, 0, MEM_RELEASE)

pm.write_int(gs+0x4405D4, 0)  # target level = Mines 1-1

print('after: screen_state', pm.read_int(gs+0x58), 'level', pm.read_int(gs+0x4405D4))
