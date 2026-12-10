def run():
    args = getScriptArgs()
    af = currentProgram.getAddressFactory()
    addr = af.getAddress(args[0])
    size = int(args[1])
    mem = currentProgram.getMemory()
    data = []
    for i in range(size):
        b = mem.getByte(addr.add(i)) & 0xFF
        data.append(b)
    print("BYTES: " + " ".join("%02X" % b for b in data))
run()
