def run():
    fm = currentProgram.getFunctionManager()
    listing = currentProgram.getListing()
    funcs = fm.getFunctions(True)
    for fn in funcs:
        body = fn.getBody()
        ins_it = listing.getInstructions(body, True)
        has_field = False
        divmod_hits = []
        for ins in ins_it:
            s = ins.toString()
            low = s.lower()
            if "4405d4" in low:
                has_field = True
            mnem = ins.getMnemonicString().upper()
            if mnem in ("SHR", "SAR", "IDIV", "DIV"):
                divmod_hits.append(s)
            elif mnem == "AND" and ("0x3" in low or ",3" in low):
                divmod_hits.append(s)
        if has_field and divmod_hits:
            print("=== %s @ %s ===" % (fn.getName(), fn.getEntryPoint()))
            for h in divmod_hits[:15]:
                print("   " + h)

run()
