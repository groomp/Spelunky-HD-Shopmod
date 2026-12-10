"""Scratch investigation: poll screen_state (global_state+0x58) plus a
window around the "other_state" static (base+0x154510, per HD-Toolbox's
constants.rs) at high frequency, logging whenever either changes, so we
can see exactly what happens in memory during a real level transition
(walking through a door) - specifically what drives/gates the
Loading1/Loading2/Loading3 (screen_state 1/2/3) states between levels.

Run this, then walk through a door in-game for a few seconds, then
Ctrl+C. Logs to stdout only (scratch tool, not part of the real app).
"""

import struct
import sys
import time

import pymem

PROCESS_NAME = "Spelunky.exe"
GLOBAL_STATE_OFFSET = 0x15446C
OTHER_STATE_OFFSET = 0x154510
SCREEN_STATE_REL = 0x58
WINDOW = 0x80  # bytes to sample around other_state


def find_pid():
    for entry in pymem.process.list_processes():
        if entry.szExeFile.decode(errors="ignore").lower() == PROCESS_NAME.lower():
            return entry.th32ProcessID
    return None


def main():
    pid = find_pid()
    if pid is None:
        print("Spelunky.exe not found.")
        sys.exit(1)
    pm = pymem.Pymem()
    pm.open_process_from_id(pid)
    base = pm.process_base.lpBaseOfDll

    prev_screen = None
    prev_window = None
    t0 = time.time()
    print("Watching... walk through a door now. Ctrl+C to stop.")
    try:
        while True:
            global_state = pm.read_uint(base + GLOBAL_STATE_OFFSET)
            screen_state = pm.read_int(global_state + SCREEN_STATE_REL)
            window = pm.read_bytes(base + OTHER_STATE_OFFSET, WINDOW)

            if screen_state != prev_screen:
                print(f"[{time.time()-t0:7.3f}s] screen_state: {prev_screen} -> {screen_state}")
                prev_screen = screen_state

            if window != prev_window:
                if prev_window is not None:
                    diffs = []
                    for i in range(0, WINDOW, 4):
                        a = prev_window[i:i+4]
                        b = window[i:i+4]
                        if a != b:
                            va = struct.unpack("<i", a)[0]
                            vb = struct.unpack("<i", b)[0]
                            diffs.append(f"+0x{i:02X}: {va} -> {vb}")
                    if diffs:
                        print(f"[{time.time()-t0:7.3f}s] other_state changed: " + "; ".join(diffs))
                prev_window = window

            time.sleep(0.02)
    except KeyboardInterrupt:
        pass


if __name__ == "__main__":
    main()
