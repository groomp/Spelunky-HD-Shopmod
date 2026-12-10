# Ghidra headless post-script (Jython). Decompiles the function
# containing a given address (not necessarily its entry point) and also
# prints the raw disassembly around that address for context.

from ghidra.app.decompiler import DecompInterface
from ghidra.util.task import ConsoleTaskMonitor

def run():
    args = getScriptArgs()
    target = currentProgram.getAddressFactory().getAddress(args[0])
    fm = currentProgram.getFunctionManager()
    fn = fm.getFunctionContaining(target)
    if fn is None:
        print("NO FUNCTION CONTAINS %s" % args[0])
        return

    print("Function: %s @ %s (target %s is +0x%x into it)" % (
        fn.getName(), fn.getEntryPoint(), target, target.subtract(fn.getEntryPoint())))

    print("\n--- disassembly around target ---")
    listing = currentProgram.getListing()
    addr = target.subtract(0x40)
    end = target.add(0x40)
    while addr.compareTo(end) <= 0:
        instr = listing.getInstructionAt(addr)
        if instr is not None:
            marker = " <== HIT" if addr.equals(target) else ""
            print("%s: %s%s" % (addr, instr, marker))
            addr = instr.getMaxAddress().next()
        else:
            addr = addr.next()

    print("\n--- decompiled ---")
    decomp = DecompInterface()
    decomp.openProgram(currentProgram)
    monitor = ConsoleTaskMonitor()
    results = decomp.decompileFunction(fn, 60, monitor)
    if results.decompileCompleted():
        print(results.getDecompiledFunction().getC())
    else:
        print("DECOMPILE FAILED: %s" % results.getErrorMessage())

run()
