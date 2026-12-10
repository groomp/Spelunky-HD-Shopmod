def run():
    args = getScriptArgs()
    mem = currentProgram.getMemory()
    for a in args:
        addr = toAddr(a)
        try:
            data = bytearray(64)
            mem.getBytes(addr, data)
            print("%s: %r" % (addr, bytes(data)))
        except Exception as e:
            print("%s: FAILED %s" % (addr, e))

run()
