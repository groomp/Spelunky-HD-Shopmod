def run():
    args = getScriptArgs()
    sym_table = currentProgram.getSymbolTable()
    fm = currentProgram.getFunctionManager()
    ref_mgr = currentProgram.getReferenceManager()
    for name in args:
        syms = sym_table.getSymbols(name)
        for sym in syms:
            addr = sym.getAddress()
            print("SYMBOL %s at %s" % (name, addr))
            refs = list(ref_mgr.getReferencesTo(addr))
            print("  %d refs" % len(refs))
            for ref in refs[:20]:
                frm = ref.getFromAddress()
                fn = fm.getFunctionContaining(frm)
                print("    from %s in %s @ %s" % (frm, fn.getName() if fn else "???", fn.getEntryPoint() if fn else "?"))
run()
