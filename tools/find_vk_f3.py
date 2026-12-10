def run():
    listing = currentProgram.getListing()
    fm = currentProgram.getFunctionManager()
    instrs = listing.getInstructions(True)
    count = 0
    for instr in instrs:
        mnem = instr.getMnemonicString()
        if mnem != "PUSH":
            continue
        for i in range(instr.getNumOperands()):
            objs = instr.getOpObjects(i)
            for obj in objs:
                try:
                    val = obj.getValue()
                except:
                    continue
                if val == 0x72:
                    fn = fm.getFunctionContaining(instr.getAddress())
                    fname = fn.getName() if fn else "???"
                    print("PUSH 0x72 at %s in %s : %s" % (instr.getAddress(), fname, instr))
                    count += 1
    print("total hits: %d" % count)

run()
