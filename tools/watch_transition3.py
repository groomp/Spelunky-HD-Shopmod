"""Scratch investigation round 3: screen_state==3 (Loading3) lasts a
consistent ~1.366s with no player input possible during it - unlike the
LevelCompleted tally screen (manual, player-paced, not a real delay).
Log every dword in global_state+0x00..0x200 whenever screen_state==3, to
find whatever counter ticks up over that fixed ~82-frame window (the
real automatic animation-duration gate we actually want to shrink).
"""

import struct
import sys
import time

import pymem

PROCESS_NAME = "Spelunky.exe"
GLOBAL_STATE_OFFSET = 0x15446C
WINDOW = 0x200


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

    prev = None
    was_in_3 = False
    t0 = time.time()
    print("Watching for screen_state==3 windows... Ctrl+C to stop.")
    try:
        while True:
            global_state = pm.read_uint(base + GLOBAL_STATE_OFFSET)
            screen_state = struct.unpack("<i", pm.read_bytes(global_state + 0x58, 4))[0]
            in_3 = screen_state == 3

            if in_3:
                data = pm.read_bytes(global_state, WINDOW)
                if was_in_3 and prev is not None:
                    diffs = []
                    for i in range(0, WINDOW, 4):
                        a, b = prev[i:i+4], data[i:i+4]
                        if a != b:
                            va = struct.unpack("<i", a)[0]
                            vb = struct.unpack("<i", b)[0]
                            diffs.append(f"+0x{i:X}: {va}->{vb}")
                    if diffs:
                        print(f"[{time.time()-t0:7.3f}s] " + "; ".join(diffs))
                elif not was_in_3:
                    print(f"[{time.time()-t0:7.3f}s] entered screen_state==3")
                prev = data
            elif was_in_3:
                print(f"[{time.time()-t0:7.3f}s] left screen_state==3 (now {screen_state})")

            was_in_3 = in_3
            time.sleep(0.01)
    except KeyboardInterrupt:
        pass


if __name__ == "__main__":
    main()
