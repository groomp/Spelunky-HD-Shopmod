"""Minimal Cheat-Engine-style exact-value scanner for Spelunky.exe, built
on the same pymem access already used throughout this project. Usage:
    python memscan.py first <value> <start_hex> <size_hex> [width]  -> writes candidates.json (width: 1,2,4; default 4)
    python memscan.py next <value>                                  -> narrows candidates.json (uses stored width)
    python memscan.py list                                          -> prints current candidates
    python memscan.py read                                          -> prints current live value at each candidate
"""
import ctypes
import ctypes.wintypes as w
import json
import os
import struct
import sys

sys.path.insert(0, os.path.dirname(os.path.abspath(__file__)) + "/..")
from spawn_item import connect

CANDIDATES_FILE = os.path.join(os.path.dirname(os.path.abspath(__file__)), "scan_candidates.json")

K32 = ctypes.windll.kernel32

MEM_COMMIT = 0x1000
PAGE_GUARD = 0x100
READABLE_PROTECT = {0x02, 0x04, 0x08, 0x20, 0x40, 0x80}

WIDTH_FMT = {1: "<b", 2: "<h", 4: "<i"}


def pack(value, width):
    return struct.pack(WIDTH_FMT[width], value)


def unpack_one(data, width):
    return struct.unpack(WIDTH_FMT[width], data)[0]


def scan_region_for_value(pm, value, start, size, width):
    pattern = pack(value, width)
    found = []
    off = 0
    CHUNK = 1 << 20
    while off < size:
        this_size = min(CHUNK, size - off)
        try:
            data = pm.read_bytes(start + off, this_size)
        except Exception:
            off += this_size
            continue
        idx = data.find(pattern)
        while idx != -1:
            found.append(start + off + idx)
            idx = data.find(pattern, idx + 1)
        off += this_size
    return found


def main():
    if len(sys.argv) < 2:
        print(__doc__)
        return
    cmd = sys.argv[1]
    pm, base = connect()

    if cmd == "first":
        value = int(sys.argv[2])
        start = int(sys.argv[3], 16)
        size = int(sys.argv[4], 16)
        width = int(sys.argv[5]) if len(sys.argv) > 5 else 4
        print("scanning 0x%x bytes from 0x%x (width=%d)..." % (size, start, width))
        found = scan_region_for_value(pm, value, start, size, width)
        with open(CANDIDATES_FILE, "w") as f:
            json.dump({"width": width, "addrs": found}, f)
        print("found %d candidates for value=%d width=%d" % (len(found), value, width))
    elif cmd == "next":
        value = int(sys.argv[2])
        with open(CANDIDATES_FILE) as f:
            state = json.load(f)
        width = state["width"]
        candidates = state["addrs"]
        kept = []
        for addr in candidates:
            try:
                data = pm.read_bytes(addr, width)
                v = unpack_one(data, width)
            except Exception:
                continue
            if v == value:
                kept.append(addr)
        with open(CANDIDATES_FILE, "w") as f:
            json.dump({"width": width, "addrs": kept}, f)
        print("narrowed from %d to %d candidates for value=%d (width=%d)" % (len(candidates), len(kept), value, width))
    elif cmd == "list":
        with open(CANDIDATES_FILE) as f:
            state = json.load(f)
        print("%d candidates (width=%d):" % (len(state["addrs"]), state["width"]))
        for addr in state["addrs"]:
            print("  0x%08x  (base+0x%x)" % (addr, addr - base))
    elif cmd == "read":
        with open(CANDIDATES_FILE) as f:
            state = json.load(f)
        width = state["width"]
        for addr in state["addrs"]:
            try:
                data = pm.read_bytes(addr, width)
                v = unpack_one(data, width)
            except Exception as e:
                v = "ERR:%s" % e
            print("0x%08x (base+0x%x) = %s" % (addr, addr - base, v))
    else:
        print("unknown command", cmd)


if __name__ == "__main__":
    main()
