def read_wide_string(addr, max_len=64):
    mem = currentProgram.getMemory()
    chars = []
    a = addr
    for i in range(max_len):
        try:
            lo = mem.getByte(a) & 0xFF
            hi = mem.getByte(a.add(1)) & 0xFF
        except Exception:
            break
        val = lo | (hi << 8)
        if val == 0:
            break
        chars.append(unichr(val))
        a = a.add(2)
    return u"".join(chars)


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
                key_addr = None
                for j in range(i - 1, max(0, i - 8), -1):
                    prev = ins_it[j]
                    s = prev.toString()
                    if "EBX" in s and prev.getMnemonicString().upper() == "MOV":
                        refs = prev.getReferencesFrom()
                        for r in refs:
                            key_addr = r.getToAddress()
                            break
                        if key_addr is None:
                            # try to parse the literal hex operand
                            parts = s.split(",")
                            if len(parts) == 2 and parts[1].strip().startswith("0x"):
                                try:
                                    key_addr = toAddr(parts[1].strip())
                                except Exception:
                                    pass
                        break
                if key_addr is not None:
                    text = read_wide_string(key_addr)
                    print(u"call @ %s key_addr=%s key=%s" % (ins.getAddress(), key_addr, text))
                else:
                    print("call @ %s key_addr=NOTFOUND" % ins.getAddress())

run()
