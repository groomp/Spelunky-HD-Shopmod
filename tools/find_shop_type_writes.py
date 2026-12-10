def run():
    listing = currentProgram.getListing()
    fm = currentProgram.getFunctionManager()
    instrs = listing.getInstructions(True)
    count = 0
    for instr in instrs:
        try:
            s = str(instr)
        except Exception:
            continue
        if "17160" in s:
            addr = instr.getAddress()
            fn = fm.getFunctionContaining(addr)
            print("%s: %s  (in %s @ %s)" % (addr, s, fn.getName() if fn else "?", fn.getEntryPoint() if fn else "?"))
            count += 1
    print("total matches:", count)

run()
