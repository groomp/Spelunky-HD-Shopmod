"""Test the real "Next Level" warp mechanism reverse-engineered from
specs.dll: call FUN_00464ee0 (the real level-regeneration function,
also used by the normal door-transition path) via a remote thread with
ESI=global_state, exactly mirroring Specs HD's own "Next Level" button
(which leaves +0x4405d4 unchanged - testing here whether that actually
advances to a fresh level or just rerolls the current one), then set
screen_state=1 to match.
"""

import ctypes
import ctypes.wintypes as w
import struct
import sys

import pymem

PROCESS_NAME = "Spelunky.exe"
GLOBAL_STATE_OFFSET = 0x15446C
WARP_FN_RVA = 0x64EE0  # FUN_00464ee0 - preferred base 0x400000

K32 = ctypes.windll.kernel32
MEM_COMMIT = 0x1000
MEM_RESERVE = 0x2000
PAGE_EXECUTE_READWRITE = 0x40
MEM_RELEASE = 0x8000

K32.VirtualAllocEx.argtypes = [w.HANDLE, ctypes.c_void_p, ctypes.c_size_t, w.DWORD, w.DWORD]
K32.VirtualAllocEx.restype = ctypes.c_void_p
K32.VirtualFreeEx.argtypes = [w.HANDLE, ctypes.c_void_p, ctypes.c_size_t, w.DWORD]
K32.CreateRemoteThread.argtypes = [w.HANDLE, ctypes.c_void_p, ctypes.c_size_t, ctypes.c_void_p, ctypes.c_void_p, w.DWORD, ctypes.c_void_p]
K32.CreateRemoteThread.restype = w.HANDLE
K32.WaitForSingleObject.argtypes = [w.HANDLE, w.DWORD]


def find_pid():
    for entry in pymem.process.list_processes():
        if entry.szExeFile.decode(errors="ignore").lower() == PROCESS_NAME.lower():
            return entry.th32ProcessID
    return None


def call_warp_fn(pm, base, global_state):
    warp_addr = base + WARP_FN_RVA

    code = b""
    code += b"\xBE" + struct.pack("<I", global_state)   # mov esi, global_state
    code += b"\xB8" + struct.pack("<I", warp_addr)       # mov eax, warp_addr
    code += b"\xFF\xD0"                                   # call eax
    code += b"\xA3\x00\x00\x00\x00"                        # mov [result_addr], eax (placeholder)
    code += b"\xC3"                                        # ret

    remote_mem = K32.VirtualAllocEx(pm.process_handle, None, 0x1000, MEM_COMMIT | MEM_RESERVE, PAGE_EXECUTE_READWRITE)
    if not remote_mem:
        raise RuntimeError("VirtualAllocEx failed")
    result_addr = remote_mem + 0x800

    patch_off = code.index(b"\xA3\x00\x00\x00\x00")
    code = code[:patch_off] + b"\xA3" + struct.pack("<I", result_addr) + code[patch_off + 5:]

    pm.write_bytes(remote_mem, code, len(code))
    pm.write_bytes(result_addr, struct.pack("<I", 0), 4)

    hthread = K32.CreateRemoteThread(pm.process_handle, None, 0, remote_mem, None, 0, None)
    if not hthread:
        raise RuntimeError("CreateRemoteThread failed")
    K32.WaitForSingleObject(hthread, 5000)
    K32.CloseHandle(hthread)

    done = pm.read_uint(result_addr)
    K32.VirtualFreeEx(pm.process_handle, remote_mem, 0, MEM_RELEASE)
    return done


def main():
    pid = find_pid()
    if pid is None:
        print("Spelunky.exe not found.")
        sys.exit(1)
    pm = pymem.Pymem()
    pm.open_process_from_id(pid)
    base = pm.process_base.lpBaseOfDll
    global_state = pm.read_uint(base + GLOBAL_STATE_OFFSET)

    screen_state_before = pm.read_int(global_state + 0x58)
    level_field_before = pm.read_int(global_state + 0x4405D4)
    print(f"before: screen_state={screen_state_before} level_field(+0x4405d4)={level_field_before}")

    if screen_state_before != 0:
        print("Not in screen_state 0 (Running) - aborting, get back into an active level first.")
        sys.exit(1)

    print("Calling the real warp function via remote thread...")
    done = call_warp_fn(pm, base, global_state)
    print(f"remote thread result marker: {done}")

    pm.write_int(global_state + 0x58, 1)  # screen_state = Loading1, matches Specs HD's own convention

    screen_state_after = pm.read_int(global_state + 0x58)
    level_field_after = pm.read_int(global_state + 0x4405D4)
    print(f"after: screen_state={screen_state_after} level_field(+0x4405d4)={level_field_after}")
    print("Check the game now.")


if __name__ == "__main__":
    main()
