def run():
    args = getScriptArgs()
    target_addr_str = args[0]
    listing = currentProgram.getListing()
    fm = currentProgram.getFunctionManager()
    instrs = listing.getInstructions(True)
    count = 0
    for instr in instrs:
        mnem = instr.getMnemonicString()
        if mnem not in ("MOV",):
            continue
        try:
            s = str(instr)
        except Exception:
            continue
        if target_addr_str in s and s.strip().startswith("MOV " + target_addr_str) == False:
            # looking for writes TO the address: pattern like "MOV [addr],reg" or "MOV dword ptr [addr],..."
            if ("[" + target_addr_str + "]") in s and s.index("[" + target_addr_str + "]") < s.index(","):
                addr = instr.getAddress()
                fn = fm.getFunctionContaining(addr)
                print("%s: %s  (in %s @ %s)" % (addr, s, fn.getName() if fn else "?", fn.getEntryPoint() if fn else "?"))
                count += 1
    print("total matches:", count)

run()
