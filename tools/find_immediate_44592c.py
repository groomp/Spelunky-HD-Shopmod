def run():
    listing = currentProgram.getListing()
    fm = currentProgram.getFunctionManager()
    instrs = listing.getInstructions(True)
    seen_funcs = {}
    count = 0
    for instr in instrs:
        for i in range(instr.getNumOperands()):
            objs = instr.getOpObjects(i)
            for obj in objs:
                try:
                    val = obj.getValue()
                except:
                    continue
                if val == 0x44592c:
                    fn = fm.getFunctionContaining(instr.getAddress())
                    fname = fn.getName() if fn else "???"
                    fentry = str(fn.getEntryPoint()) if fn else "?"
                    print("44592c at %s in %s @ %s : %s" % (instr.getAddress(), fname, fentry, instr))
                    seen_funcs[fname] = fentry
                    count += 1
    print("total hits: %d" % count)
    for name, entry in seen_funcs.items():
        print("FUNC %s @ %s" % (name, entry))

run()
