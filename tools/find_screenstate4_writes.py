def run():
    listing = currentProgram.getListing()
    instrs = listing.getInstructions(True)
    for instr in instrs:
        mnem = instr.getMnemonicString()
        if mnem == "MOV":
            try:
                s = instr.toString()
            except Exception:
                continue
            if "0x58]" in s or "+0x58]" in s.replace(" ",""):
                if ",0x4" in s.replace(" ","") or ", 4" in s:
                    print("%s: %s" % (instr.getAddress(), s))
run()
