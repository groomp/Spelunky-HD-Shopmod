def run():
    args = getScriptArgs()
    fm = currentProgram.getFunctionManager()
    af = currentProgram.getAddressFactory()
    addr = af.getAddress(args[0])
    fn = fm.getFunctionContaining(addr)
    if fn:
        print("function: %s @ %s - %s" % (fn.getName(), fn.getEntryPoint(), fn.getBody().getMaxAddress()))
    else:
        print("no function containing", addr)
run()
