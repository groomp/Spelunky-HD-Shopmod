def run():
    args = getScriptArgs()
    fm = currentProgram.getFunctionManager()
    from ghidra.app.decompiler import DecompInterface
    ifc = DecompInterface()
    ifc.openProgram(currentProgram)
    af = currentProgram.getAddressFactory()
    for a in args:
        addr = af.getAddress(a)
        fn = fm.getFunctionAt(addr)
        if fn is None:
            print("no function at %s" % a)
            continue
        res = ifc.decompileFunction(fn, 60, None)
        print("==== %s @ %s ====" % (fn.getName(), addr))
        if res.decompileCompleted():
            print(res.getDecompiledFunction().getC())
        else:
            print("FAILED: %s" % res.getErrorMessage())
run()
