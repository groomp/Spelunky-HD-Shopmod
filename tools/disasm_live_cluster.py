"""Disassemble a window of live process memory with capstone, annotating
any reference to the level field (0x4405D4) or renderer-pointer-ish small
offsets. Usage: python disasm_live_cluster.py <static_lo_hex> <static_hi_hex> [pad_before] [pad_after]
Addresses are given as STATIC (Ghidra 0x400000-image) hex; converted to live via live_base.
"""
import sys
import os

sys.path.insert(0, os.path.dirname(os.path.abspath(__file__)) + "/..")
from spawn_item import connect
import capstone

GHIDRA_IMAGE_BASE = 0x400000


def main():
    static_lo = int(sys.argv[1], 16)
    static_hi = int(sys.argv[2], 16)
    pad_before = int(sys.argv[3], 16) if len(sys.argv) > 3 else 0x40
    pad_after = int(sys.argv[4], 16) if len(sys.argv) > 4 else 0x30

    pm, live_base = connect()
    offset = live_base - GHIDRA_IMAGE_BASE

    live_lo = static_lo + offset - pad_before
    live_hi = static_hi + offset + pad_after
    size = live_hi - live_lo

    print("disassembling live 0x%08x - 0x%08x (static 0x%08x - 0x%08x), %d bytes" %
          (live_lo, live_hi, static_lo, static_hi, size))

    data = pm.read_bytes(live_lo, size)

    md = capstone.Cs(capstone.CS_ARCH_X86, capstone.CS_MODE_32)
    md.detail = False

    for insn in md.disasm(data, live_lo):
        static_addr = insn.address - offset
        marker = ""
        if "4405d4" in insn.op_str.lower() or "4405D4" in insn.op_str:
            marker = "  <=== LEVEL FIELD"
        print("0x%08x (static 0x%08x): %-8s %s%s" %
              (insn.address, static_addr, insn.mnemonic, insn.op_str, marker))


if __name__ == "__main__":
    main()
