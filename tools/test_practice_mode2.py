"""Test automatic instant-warp-on-exit: the moment screen_state leaves
Running (0) - i.e. you walk into a door - immediately call the real
level-regeneration function (FUN_00464ee0, reverse-engineered from
specs.dll's own "Next Level" button) and set screen_state back to
Loading1 (1), skipping the entire tally/fade sequence. Repeatable
across multiple real transitions, to confirm it's safe to wire into
Shopmod for real.
"""

import ctypes
import ctypes.wintypes as w
import struct
import sys
import time

import pymem

PROCESS_NAME = "Spelunky.exe"
GLOBAL_STATE_OFFSET = 0x15446C
WARP_FN_RVA = 0x64EE0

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
    code += b"\xBE" + struct.pack("<I", global_state)
    code += b"\xB8" + struct.pack("<I", warp_addr)
    code += b"\xFF\xD0"
    code += b"\xA3\x00\x00\x00\x00"
    code += b"\xC3"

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

    # Only the real Loading1/2/3 states mean "door transition in
    # progress" - screen_state != 0 ALSO matches death (30), victory
    # (18/19/20), the tally screen (11), etc. Triggering the warp during
    # one of those (confirmed live: it crashed on death) calls the
    # level-regeneration function in a completely wrong context. Only
    # ever trigger on the actual Loading states.
    DOOR_TRANSITION_STATES = {1, 2, 3}

    # A real transition repositions the player away from the door tile
    # as part of its own bookkeeping - our instant warp doesn't, so the
    # same door-entry trigger can refire the instant screen_state settles
    # back to 0, stacking another regeneration on top before the last
    # one's side effects have even settled (confirmed live: 4 warps in
    # under 600ms). A cooldown after each warp - not just watching for
    # screen_state==0 - prevents that.
    COOLDOWN_SECONDS = 1.5
    warped_this_episode = False
    last_warp_time = -999.0
    t0 = time.time()
    print("Auto-warp armed. Walk into doors to test. Ctrl+C to stop.")
    try:
        while True:
            now = time.time()
            global_state = pm.read_uint(base + GLOBAL_STATE_OFFSET)
            screen_state = pm.read_int(global_state + 0x58)
            if screen_state in DOOR_TRANSITION_STATES:
                if (not warped_this_episode) and (now - last_warp_time >= COOLDOWN_SECONDS):
                    print(f"[{now-t0:7.3f}s] screen_state={screen_state} -> warping")
                    # Mirror Specs HD's own "Next Level" exactly - it
                    # saves +0x4405d4 before the call and restores it
                    # right after, implying the generator leaves that
                    # field in a state that's only valid transiently,
                    # not safe to leave as-is afterward.
                    saved_4405d4 = pm.read_int(global_state + 0x4405D4)
                    call_warp_fn(pm, base, global_state)
                    pm.write_int(global_state + 0x4405D4, saved_4405d4)
                    pm.write_int(global_state + 0x58, 1)
                    warped_this_episode = True
                    last_warp_time = now
            else:
                warped_this_episode = False
            time.sleep(0.02)
    except KeyboardInterrupt:
        pass


if __name__ == "__main__":
    main()
