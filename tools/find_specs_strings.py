# Ghidra headless post-script (Jython), run against the specs.dll
# project (SpecsProj). Finds strings related to the level-select grid
# and item spawning/equipping, and all code refs + containing functions.

from ghidra.util.task import ConsoleTaskMonitor

def run():
    fm = currentProgram.getFunctionManager()
    ref_mgr = currentProgram.getReferenceManager()
    listing = currentProgram.getListing()

    targets = ["Level", "Jetpack", "Compass", "Teleport", "Bomb", "Rope",
               "Spawn", "Give", "Equip", "Inventory", "Item", "Select",
               "Warp", "Next Level", "Start"]

    data_iter = listing.getDefinedData(True)
    found = {}
    for data in data_iter:
        try:
            val = data.getValue()
        except Exception:
            continue
        if val is None:
            continue
        sval = str(val)
        if len(sval) < 2 or len(sval) > 80:
            continue
        for t in targets:
            if t.lower() in sval.lower():
                found.setdefault(sval, data.getAddress())
                break

    print("found %d candidate strings" % len(found))
    for sval, addr in sorted(found.items()):
        refs = list(ref_mgr.getReferencesTo(addr))
        print("STRING '%s' at %s (%d refs)" % (sval, addr, len(refs)))
        for ref in refs:
            frm = ref.getFromAddress()
            fn = fm.getFunctionContaining(frm)
            print("    from %s in function %s @ %s" % (
                frm, fn.getName() if fn else "???", fn.getEntryPoint() if fn else "?"))

run()
