def run():
    target = currentProgram.getAddressFactory().getAddress("00535b28")
    listing = currentProgram.getListing()
    fm = currentProgram.getFunctionManager()
    instrs = listing.getInstructions(True)
    count = 0
    for instr in instrs:
        for i in range(instr.getNumOperands()):
            objs = instr.getOpObjects(i)
            for obj in objs:
                hit = False
                try:
                    if obj.equals(target):
                        hit = True
                except Exception:
                    pass
                if not hit:
                    try:
                        if obj.getValue() == 0x535b28:
                            hit = True
                    except Exception:
                        pass
                if hit:
                    fn = fm.getFunctionContaining(instr.getAddress())
                    fname = fn.getName() if fn else "???"
                    print("535b28 at %s in %s : %s" % (instr.getAddress(), fname, instr))
                    count += 1
    print("total hits: %d" % count)

run()
