# Ghidra headless post-script (Jython). Scans every instruction in the
# program for a MOV of a small immediate (0-40) into [reg+0x58] - the
# screen_state field offset - to find every function that writes it,
# not just ones already known to reference the global_state static
# directly (misses cases where the pointer is passed in as a parameter
# instead of re-read from the static each time).

def run():
    listing = currentProgram.getListing()
    fm = currentProgram.getFunctionManager()
    instrs = listing.getInstructions(True)

    hits = []
    count = 0
    for instr in instrs:
        count += 1
        mnem = instr.getMnemonicString()
        if mnem != "MOV":
            continue
        try:
            op1 = instr.getDefaultOperandRepresentation(1)
        except Exception:
            continue
        # Looking for the literal pattern "+ 0x58]" in the destination operand text and a small immediate source
        op0 = instr.getDefaultOperandRepresentation(0)
        if "0x58]" not in op0:
            continue
        try:
            val = instr.getScalar(1)
            if val is None:
                continue
            ival = val.getSignedValue()
        except Exception:
            continue
        if not (0 <= ival <= 40):
            continue
        addr = instr.getAddress()
        fn = fm.getFunctionContaining(addr)
        hits.append((str(addr), str(fn.getEntryPoint()) if fn else "?", fn.getName() if fn else "?", ival, str(instr)))

    print("scanned %d instructions" % count)
    print("found %d candidate screen_state writes" % len(hits))
    for addr, fentry, fname, ival, text in hits:
        print("%s in %s @ %s : value=%d : %s" % (addr, fname, fentry, ival, text))

run()
