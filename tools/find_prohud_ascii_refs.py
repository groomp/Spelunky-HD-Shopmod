def run():
    fm = currentProgram.getFunctionManager()
    ref_mgr = currentProgram.getReferenceManager()
    mem = currentProgram.getMemory()
    pattern = "Pro_HUD".encode()  # ASCII, not wide
    found = []
    for blk in list(mem.getBlocks()):
        if not blk.isInitialized():
            continue
        start = blk.getStart()
        size = blk.getSize()
        if size > 20000000:
            size = 20000000
        data = bytearray(size)
        n = mem.getBytes(start, data)
        raw = bytes(data)
        idx = raw.find(pattern)
        while idx != -1 and idx < n:
            found.append(start.add(idx))
            idx = raw.find(pattern, idx + 1)
    print("found %d occurrences of ASCII Pro_HUD" % len(found))
    for addr in found:
        print("  at %s" % addr)
        refs = list(ref_mgr.getReferencesTo(addr))
        for ref in refs:
            frm = ref.getFromAddress()
            fn = fm.getFunctionContaining(frm)
            fname = "???"
            fentry = "?"
            if fn is not None:
                fname = fn.getName()
                fentry = fn.getEntryPoint()
            print("    ref from %s in %s @ %s" % (frm, fname, fentry))

run()
