def run():
    fm = currentProgram.getFunctionManager()
    listing = currentProgram.getListing()
    symtab = currentProgram.getSymbolTable()
    targets = []
    for name in ["GetAsyncKeyState", "GetKeyState", "GetKeyboardState"]:
        syms = symtab.getSymbols(name)
        for s in syms:
            targets.append((name, s.getAddress()))
    print("import thunks found: %s" % str(targets))

    refMgr = currentProgram.getReferenceManager()
    for name, addr in targets:
        refs = refMgr.getReferencesTo(addr)
        for ref in refs:
            callAddr = ref.getFromAddress()
            instr = listing.getInstructionAt(callAddr)
            if instr is None or instr.getMnemonicString() != "CALL":
                continue
            fn = fm.getFunctionContaining(callAddr)
            fname = fn.getName() if fn else "???"
            # walk backwards a few instructions to find the PUSH right before this call
            prev = listing.getInstructionBefore(callAddr)
            pushval = None
            steps = 0
            while prev is not None and steps < 5:
                if prev.getMnemonicString() == "PUSH":
                    try:
                        pushval = prev.getOpObjects(0)[0].getValue()
                    except Exception:
                        pushval = None
                    break
                prev = listing.getInstructionBefore(prev.getAddress())
                steps += 1
            print("%s call at %s in %s, nearest PUSH value: %s" % (name, callAddr, fname, hex(pushval) if pushval is not None else "?"))

run()
