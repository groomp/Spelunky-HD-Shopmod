"""Standalone test: the moment screen_state is the tally screen (11) or
any of the Loading1/2/3 transition screens (1/2/3), force it straight to
Running (0). Scoring/bonus bookkeeping doesn't matter for practice, so
this skips replicating the real dismiss code's side effects entirely -
just the blunt version, tested live to see if it's visually/functionally
safe before wiring it into Shopmod for real.

Run this while playing, then trigger several level transitions and
watch what actually happens in-game. Ctrl+C to stop.
"""

import sys
import time

import pymem

PROCESS_NAME = "Spelunky.exe"
GLOBAL_STATE_OFFSET = 0x15446C
SCREEN_STATE_OFFSET = 0x58
SUB_STATE_OFFSET = 0x5C

TALLY_SCREEN = 11
LOADING3 = 3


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

    t0 = time.time()
    print("Auto-confirming tally screen only (11 -> 3). Ctrl+C to stop.")
    try:
        while True:
            global_state = pm.read_uint(base + GLOBAL_STATE_OFFSET)
            screen_state = pm.read_int(global_state + SCREEN_STATE_OFFSET)
            if screen_state == TALLY_SCREEN:
                print(f"[{time.time()-t0:7.3f}s] auto-confirming tally screen")
                pm.write_int(global_state + SCREEN_STATE_OFFSET, LOADING3)
                pm.write_int(global_state + SUB_STATE_OFFSET, 0)
            time.sleep(0.02)
    except KeyboardInterrupt:
        pass


if __name__ == "__main__":
    main()
