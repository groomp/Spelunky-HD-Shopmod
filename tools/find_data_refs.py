def run():
    args = getScriptArgs()
    fm = currentProgram.getFunctionManager()
    ref_mgr = currentProgram.getReferenceManager()
    af = currentProgram.getAddressFactory()
    for arg in args:
        addr = af.getAddress(arg)
        refs = list(ref_mgr.getReferencesTo(addr))
        print("=== refs to %s: %d ===" % (addr, len(refs)))
        for ref in refs:
            frm = ref.getFromAddress()
            fn = fm.getFunctionContaining(frm)
            print("  from %s in %s @ %s" % (frm, fn.getName() if fn else "???", fn.getEntryPoint() if fn else "?"))

run()
