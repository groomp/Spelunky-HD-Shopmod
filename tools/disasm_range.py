# Ghidra headless post-script (Jython). Dumps raw disassembly for an
# address range, to see real register/stack setup Ghidra's decompiler
# collapsed into in_stack_*/extraout_* pseudo-variables.
def run():
    args = getScriptArgs()
    start = currentProgram.getAddressFactory().getAddress(args[0])
    end = currentProgram.getAddressFactory().getAddress(args[1])
    listing = currentProgram.getListing()
    addr = start
    while addr.compareTo(end) <= 0:
        instr = listing.getInstructionAt(addr)
        if instr is None:
            addr = addr.next()
            continue
        print("%s: %s" % (addr, instr))
        addr = instr.getMaxAddress().next()

run()
