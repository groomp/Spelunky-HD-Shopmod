def run():
    args = getScriptArgs()
    fm = currentProgram.getFunctionManager()
    for arg in args:
        addr = currentProgram.getAddressFactory().getAddress(arg)
        fn = fm.getFunctionContaining(addr)
        if fn:
            print("%s is inside %s @ %s (ends %s)" % (addr, fn.getName(), fn.getEntryPoint(), fn.getBody().getMaxAddress()))
        else:
            print("%s: no containing function found" % addr)
run()
