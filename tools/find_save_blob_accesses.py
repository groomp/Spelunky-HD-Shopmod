# Ghidra headless post-script (Jython). Scans every instruction for a
# reference to an offset within the save-blob's live memory range
# (global_state+0x4459c8 .. +0x4466a0, matching spelunky_save.sav's
# 3224-byte size - see FUN_0048c2d0, which memcpy's the loaded save
# file directly into that address), to find every function that reads
# or writes an individual save field - looking for whatever gates the
# tutorial-intro journal sequence.

BLOB_START = 0x4459c8
BLOB_END = 0x4459c8 + 3224  # 0x4466a0

def run():
    listing = currentProgram.getListing()
    fm = currentProgram.getFunctionManager()
    instrs = listing.getInstructions(True)

    hits = {}
    count = 0
    for instr in instrs:
        count += 1
        try:
            n = instr.getNumOperands()
        except Exception:
            continue
        for i in range(n):
            try:
                scalars = instr.getScalars(i)
            except Exception:
                continue
            for sc in scalars:
                val = sc.getUnsignedValue()
                if BLOB_START <= val < BLOB_END:
                    addr = instr.getAddress()
                    fn = fm.getFunctionContaining(addr)
                    key = str(fn.getEntryPoint()) if fn else "?"
                    name = fn.getName() if fn else "???"
                    offset = val - BLOB_START
                    hits.setdefault(key, {"name": name, "offsets": set(), "addrs": []})
                    hits[key]["offsets"].add(offset)
                    hits[key]["addrs"].append((str(addr), offset, str(instr)))

    print("scanned %d instructions" % count)
    print("functions touching save blob range: %d" % len(hits))
    for key in sorted(hits.keys()):
        info = hits[key]
        offs = sorted(info["offsets"])
        print("%s @ %s : %d distinct offsets: %s" % (info["name"], key, len(offs), offs[:20]))

    print("")
    print("=== detail ===")
    for key in sorted(hits.keys()):
        info = hits[key]
        print("--- %s @ %s ---" % (info["name"], key))
        for addr, off, text in info["addrs"][:10]:
            print("  %s (blob+0x%x): %s" % (addr, off, text))

run()
