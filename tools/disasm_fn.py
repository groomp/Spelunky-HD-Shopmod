def run():
    args = getScriptArgs()
    fm = currentProgram.getFunctionManager()
    listing = currentProgram.getListing()
    for a in args:
        addr = toAddr(a)
        fn = fm.getFunctionAt(addr)
        if fn is None:
            print("no function at %s" % a)
            continue
        print("==== %s @ %s ====" % (fn.getName(), addr))
        ins_it = listing.getInstructions(fn.getBody(), True)
        for ins in ins_it:
            print("%s: %s" % (ins.getAddress(), ins.toString()))

run()
