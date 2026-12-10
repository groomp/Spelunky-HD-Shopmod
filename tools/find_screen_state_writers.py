# Ghidra headless post-script (Jython). Finds every function that reads
# the global_state pointer (base+0x15446C, i.e. image-base-relative
# 0x55446C for the default 0x400000 load base) and whose decompiled text
# mentions offset 0x58 (screen_state's field offset off that pointer) -
# candidates for the function(s) that drive screen_state transitions
# between levels (Loading1/2/3, LevelCompleted, Running).

from ghidra.app.decompiler import DecompInterface
from ghidra.util.task import ConsoleTaskMonitor

GLOBAL_STATE_STATIC_ADDR = "0055446c"

def run():
    fm = currentProgram.getFunctionManager()
    ref_mgr = currentProgram.getReferenceManager()
    decomp = DecompInterface()
    decomp.openProgram(currentProgram)
    monitor = ConsoleTaskMonitor()

    target = currentProgram.getAddressFactory().getAddress(GLOBAL_STATE_STATIC_ADDR)
    refs = list(ref_mgr.getReferencesTo(target))
    print("total refs to global_state static: %d" % len(refs))

    seen_fns = set()
    candidates = []
    for ref in refs:
        frm = ref.getFromAddress()
        fn = fm.getFunctionContaining(frm)
        if fn is None:
            continue
        entry = str(fn.getEntryPoint())
        if entry in seen_fns:
            continue
        seen_fns.add(entry)

        results = decomp.decompileFunction(fn, 60, monitor)
        if not results.decompileCompleted():
            print("DECOMPILE FAILED for %s @ %s: %s" % (fn.getName(), entry, results.getErrorMessage()))
            continue
        code = results.getDecompiledFunction().getC()
        if "0x58" in code or "+ 88" in code or "[88]" in code:
            candidates.append((fn.getName(), entry, code))

    print("candidate functions mentioning offset 0x58/88: %d" % len(candidates))
    for name, entry, code in candidates:
        print("=" * 20 + (" %s @ %s " % (name, entry)) + "=" * 20)
        print(code)
        print("")

run()
