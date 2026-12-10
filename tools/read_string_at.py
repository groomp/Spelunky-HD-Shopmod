def run():
    args = getScriptArgs()
    listing = currentProgram.getListing()
    for arg in args:
        addr = currentProgram.getAddressFactory().getAddress(arg)
        data = listing.getDataAt(addr)
        if data is not None:
            print("%s: %s = %s" % (arg, data.getDataType(), data.getValue()))
        else:
            # not defined as data - just dump raw bytes as ascii
            mem = currentProgram.getMemory()
            buf = []
            a = addr
            for i in range(40):
                b = mem.getByte(a)
                if b == 0:
                    break
                buf.append(chr(b & 0xff))
                a = a.add(1)
            print("%s: raw bytes = %s" % (arg, "".join(buf)))

run()
