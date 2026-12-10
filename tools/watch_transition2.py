"""Scratch investigation round 2: watch the specific global_state fields
found by decompiling FUN_004503c0 (the player entity's own update tick,
which sets screen_state=3 on door entry) - screen_state(+0x58), the
secondary sub-state(+0x5c), the <3 door-entry debounce counter
(+0x4405d4), and a cluster of nearby flag/counter fields it also
touches - during a real level transition, to find which one is an
actual multi-second frame counter (the real animation-duration gate)
vs. a one-shot flag.

Run this, then walk through a door in-game for a few seconds, then
Ctrl+C.
"""

import struct
import sys
import time

import pymem

PROCESS_NAME = "Spelunky.exe"
GLOBAL_STATE_OFFSET = 0x15446C

# (label, start_offset, length_in_bytes) - all relative to global_state
REGIONS = [
    ("core (0x40-0x60)", 0x40, 0x20),
    ("4405d0 cluster", 0x4405d0, 0x20),
    ("440600 cluster", 0x440600, 0x30),
    ("445920 cluster", 0x445920, 0xE0),
]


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

    prev = {}
    t0 = time.time()
    print("Watching... walk through a door now. Ctrl+C to stop.")
    try:
        while True:
            global_state = pm.read_uint(base + GLOBAL_STATE_OFFSET)
            for label, off, length in REGIONS:
                data = pm.read_bytes(global_state + off, length)
                old = prev.get(label)
                if old is not None and old != data:
                    diffs = []
                    for i in range(0, length, 4):
                        a, b = old[i:i+4], data[i:i+4]
                        if a != b:
                            va = struct.unpack("<i", a)[0]
                            vb = struct.unpack("<i", b)[0]
                            diffs.append(f"+0x{off+i:X}: {va} -> {vb}")
                    if diffs:
                        print(f"[{time.time()-t0:7.3f}s] {label}: " + "; ".join(diffs))
                prev[label] = data
            time.sleep(0.02)
    except KeyboardInterrupt:
        pass


if __name__ == "__main__":
    main()
