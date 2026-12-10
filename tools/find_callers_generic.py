def run():
    args = getScriptArgs()
    target_addr = currentProgram.getAddressFactory().getAddress(args[0])
    fm = currentProgram.getFunctionManager()
    ref_mgr = currentProgram.getReferenceManager()
    refs = list(ref_mgr.getReferencesTo(target_addr))
    print("total refs to %s: %d" % (args[0], len(refs)))
    seen = {}
    for ref in refs:
        frm = ref.getFromAddress()
        fn = fm.getFunctionContaining(frm)
        fname = fn.getName() if fn else "???"
        fentry = str(fn.getEntryPoint()) if fn else "?"
        print("  %s  type=%s  in function %s @ %s" % (frm, ref.getReferenceType(), fname, fentry))
        seen[fname] = fentry
    print("---distinct callers---")
    for name, entry in seen.items():
        print("FUNC %s @ %s" % (name, entry))

run()
