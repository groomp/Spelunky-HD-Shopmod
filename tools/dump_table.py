def run():
    args = getScriptArgs()
    mem = currentProgram.getMemory()
    fm = currentProgram.getFunctionManager()
    start = currentProgram.getAddressFactory().getAddress(args[0])
    count = int(args[1])
    a = start
    for i in range(count):
        try:
            val = mem.getInt(a)
        except Exception:
            val = None
        # interpret as both a possible pointer-to-string and a possible code pointer
        info = ""
        try:
            if val is not None and val != 0:
                uval = val & 0xffffffff
                if 0x10000000 <= uval < 0x10200000:
                    target = currentProgram.getAddressFactory().getAddress("0x%x" % uval)
                    data = currentProgram.getListing().getDataAt(target)
                    if data is not None and data.hasStringValue():
                        info = "-> STRING '%s'" % str(data.getValue())
                    else:
                        fn = fm.getFunctionAt(target)
                        if fn is not None:
                            info = "-> FUNCTION %s" % fn.getName()
        except Exception as e:
            info = "(err: %s)" % e
        print("%s: 0x%08x %s" % (a, val if val is not None else 0, info))
        a = a.add(4)

run()
