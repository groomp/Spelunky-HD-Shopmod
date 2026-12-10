def run():
    args = getScriptArgs()
    mem = currentProgram.getMemory()
    for arg in args:
        addr = currentProgram.getAddressFactory().getAddress(arg)
        buf = []
        a = addr
        for i in range(40):
            b = mem.getByte(a)
            if b == 0:
                break
            buf.append(chr(b & 0xff))
            a = a.add(1)
        print("%s: '%s'" % (arg, "".join(buf)))

run()
