def run():
    fm = currentProgram.getFunctionManager()
    af = currentProgram.getAddressFactory()
    from ghidra.app.decompiler import DecompInterface
    decomp = DecompInterface()
    decomp.openProgram(currentProgram)
    addr = af.getAddress("004dd760")
    fn = fm.getFunctionAt(addr)
    print("==================== %s @ %s ====================" % (fn.getName(), fn.getEntryPoint()))
    res = decomp.decompileFunction(fn, 60, None)
    print(res.getDecompiledFunction().getC())

run()
