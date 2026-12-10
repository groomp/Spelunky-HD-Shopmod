# Ghidra headless post-script (Jython). Finds the "spelunky_save" string
# and its cross-references, and decompiles the containing function(s).

from ghidra.app.decompiler import DecompInterface
from ghidra.util.task import ConsoleTaskMonitor

def run():
    fm = currentProgram.getFunctionManager()
    ref_mgr = currentProgram.getReferenceManager()
    listing = currentProgram.getListing()
    decomp = DecompInterface()
    decomp.openProgram(currentProgram)
    monitor = ConsoleTaskMonitor()

    target_strings = ["spelunky_save", "tutorial", "Tutorial"]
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

    if not found_any:
        print("No matching strings found.")

run()
