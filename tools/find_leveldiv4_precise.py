def run():
    fm = currentProgram.getFunctionManager()
    listing = currentProgram.getListing()
    funcs = fm.getFunctions(True)
    for fn in funcs:
        body = fn.getBody()
        ins_it = list(listing.getInstructions(body, True))
        # find instructions that read [reg+0x4405d4] into some register
        load_regs = []
        for i in range(len(ins_it)):
            ins = ins_it[i]
            s = ins.toString().lower()
            if "4405d4" in s and ins.getMnemonicString().upper() == "MOV":
                # try to get destination register name (first operand)
                try:
                    reg = ins.getRegister(0)
                    if reg is not None:
                        load_regs.append((i, reg.getName()))
                except Exception:
                    pass
        if not load_regs:
            continue
        # for each load, scan forward up to 12 instructions for a SAR/IDIV
        # on the SAME register (signed div-by-4 idiom) or AND with 3
        for (i, regname) in load_regs:
            for j in range(i, min(i + 15, len(ins_it))):
                ins2 = ins_it[j]
                mnem = ins2.getMnemonicString().upper()
                s2 = ins2.toString()
                if mnem in ("SAR", "IDIV") and regname.upper() in s2.upper():
                    print("=== %s @ %s === load@%s div@%s" % (fn.getName(), fn.getEntryPoint(), ins_it[i].getAddress(), ins2.getAddress()))
                    for k in range(max(0, i-2), min(len(ins_it), j+3)):
                        print("    " + ins_it[k].toString())
                    break

run()
