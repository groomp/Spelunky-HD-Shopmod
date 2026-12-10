# Ghidra headless post-script (Jython). Finds the "Next Level" string,
# its cross-references, and decompiles the containing function(s).

from ghidra.app.decompiler import DecompInterface
from ghidra.util.task import ConsoleTaskMonitor
from ghidra.program.model.data import StringDataType

def run():
    fm = currentProgram.getFunctionManager()
    ref_mgr = currentProgram.getReferenceManager()
    listing = currentProgram.getListing()
    decomp = DecompInterface()
    decomp.openProgram(currentProgram)
    monitor = ConsoleTaskMonitor()

    target_strings = ["Next Level", "NextLevel", "next_level"]
    found_any = False

    data_iter = listing.getDefinedData(True)
    for data in data_iter:
        try:
            val = data.getValue()
        except Exception:
            continue
        if val is None:
            continue
        sval = str(val)
        for t in target_strings:
            if t in sval:
                found_any = True
                addr = data.getAddress()
                print("STRING '%s' at %s" % (sval, addr))
                refs = list(ref_mgr.getReferencesTo(addr))
                print("  refs: %d" % len(refs))
                for ref in refs:
                    frm = ref.getFromAddress()
                    fn = fm.getFunctionContaining(frm)
                    print("    from %s in function %s @ %s" % (
                        frm, fn.getName() if fn else "???", fn.getEntryPoint() if fn else "?"))
                    if fn is not None:
                        results = decomp.decompileFunction(fn, 60, monitor)
                        if results.decompileCompleted():
                            print("    --- decompiled %s ---" % fn.getName())
                            print(results.getDecompiledFunction().getC())
                        else:
                            print("    DECOMPILE FAILED: %s" % results.getErrorMessage())

    if not found_any:
        print("No matching strings found as defined Data - trying raw memory search instead.")

run()
