def run():
    args = getScriptArgs()
    target = int(args[0], 16)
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
                if val == target:
                    fn = fm.getFunctionContaining(instr.getAddress())
                    fname = fn.getName() if fn else "???"
                    fentry = str(fn.getEntryPoint()) if fn else "?"
                    print("%s at %s in %s @ %s : %s" % (args[0], instr.getAddress(), fname, fentry, instr))
                    seen_funcs[fname] = fentry
                    count += 1
    print("total hits: %d" % count)
    for name, entry in seen_funcs.items():
        print("FUNC %s @ %s" % (name, entry))

run()
