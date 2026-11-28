# Ghidra headless post-script (Jython). Finds every call site that
# targets a given function address, and the containing function.
from ghidra.util.task import ConsoleTaskMonitor

def run():
    args = getScriptArgs()
    fm = currentProgram.getFunctionManager()
    ref_mgr = currentProgram.getReferenceManager()
    af = currentProgram.getAddressFactory()

    for arg in args:
        addr = af.getAddress(arg)
        fn = fm.getFunctionAt(addr)
        print("=== callers of %s @ %s ===" % (fn.getName() if fn else "?", addr))
        refs = list(ref_mgr.getReferencesTo(addr))
        for ref in refs:
            frm = ref.getFromAddress()
            caller = fm.getFunctionContaining(frm)
            print("  from %s in %s @ %s (%s)" % (
                frm, caller.getName() if caller else "???",
                caller.getEntryPoint() if caller else "?", ref.getReferenceType()))

run()
