def run():
    fm = currentProgram.getFunctionManager()
    listing = currentProgram.getListing()
    funcs = fm.getFunctions(True)
    results = []
    for fn in funcs:
        body = fn.getBody()
        ins_it = listing.getInstructions(body, True)
        hit = False
        for ins in ins_it:
            s = ins.toString()
            if "4405c8" in s.lower():
                hit = True
                break
        if hit:
            results.append(fn)
    print("functions referencing 0x4405c8 (Pro HUD flag): %d" % len(results))
    for fn in results:
        print("  %s @ %s (size=%d)" % (fn.getName(), fn.getEntryPoint(), fn.getBody().getNumAddresses()))

run()
