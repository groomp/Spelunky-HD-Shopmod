def run():
    fm = currentProgram.getFunctionManager()
    listing = currentProgram.getListing()
    fn = fm.getFunctionAt(toAddr("00457900"))
    body = fn.getBody()
    ins_it = list(listing.getInstructions(body, True))
    target = toAddr("00462f80")
    for i in range(len(ins_it)):
        ins = ins_it[i]
        if ins.getMnemonicString().upper() == "CALL":
            flows = ins.getFlows()
            if target in flows:
                # walk backwards up to 6 instructions looking for EBX load
                key = None
                for j in range(i - 1, max(0, i - 8), -1):
                    prev = ins_it[j]
                    s = prev.toString()
                    if "EBX" in s and ("MOV" in prev.getMnemonicString().upper()):
                        # try to resolve any referenced data as a string
                        refs = prev.getReferencesFrom()
                        for r in refs:
                            d = listing.getDataAt(r.getToAddress())
                            if d is not None:
                                try:
                                    val = d.getValue()
                                    if isinstance(val, str):
                                        key = val
                                except Exception:
                                    pass
                        if key is None:
                            key = s
                        break
                print("call @ %s key=%r" % (ins.getAddress(), key))

run()
