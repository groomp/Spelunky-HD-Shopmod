# Ghidra headless post-script (Jython). Decompiles a function by address
# in the already-imported/analyzed specs.dll project, plus dumps its
# disassembly prologue (first ~30 instructions) to see the real
# calling convention (arg count/registers) Ghidra's decompiler may be
# obscuring with extraout_* pseudo-variables.

from ghidra.app.decompiler import DecompInterface
from ghidra.util.task import ConsoleTaskMonitor

def run():
    args = getScriptArgs()
    fm = currentProgram.getFunctionManager()
    decomp = DecompInterface()
    decomp.openProgram(currentProgram)
    monitor = ConsoleTaskMonitor()
    listing = currentProgram.getListing()

    for arg in args:
        addr = currentProgram.getAddressFactory().getAddress(arg)
        fn = fm.getFunctionAt(addr)
        if fn is None:
            print("NO FUNCTION AT %s" % arg)
            continue
        print("=" * 20 + (" %s @ %s  calling_convention=%s  params=%s " % (
            fn.getName(), addr, fn.getCallingConventionName(), fn.getParameterCount())) + "=" * 20)

        print("--- prologue disassembly ---")
        a = fn.getEntryPoint()
        for _ in range(35):
            instr = listing.getInstructionAt(a)
            if instr is None:
                break
            print("%s: %s" % (a, instr))
            a = instr.getMaxAddress().next()

        print("--- decompiled ---")
        results = decomp.decompileFunction(fn, 60, monitor)
        if results.decompileCompleted():
            print(results.getDecompiledFunction().getC())
        else:
            print("DECOMPILE FAILED: %s" % results.getErrorMessage())
        print("")

run()
