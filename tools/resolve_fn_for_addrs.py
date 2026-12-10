def run():
    args = getScriptArgs()
    fm = currentProgram.getFunctionManager()
    for a in args:
        addr = toAddr(a)
        fn = fm.getFunctionContaining(addr)
        if fn is None:
            print("%s -> NO FUNCTION" % a)
        else:
            print("%s -> %s @ %s (size=%d)" % (a, fn.getName(), fn.getEntryPoint(), fn.getBody().getNumAddresses()))

run()
