def run():
    listing = currentProgram.getListing()
    data_it = currentProgram.getListing().getDefinedData(True)
    count = 0
    for d in data_it:
        try:
            val = d.getValue()
            if isinstance(val, str) and ("adventure" in val.lower() or "end run" in val.lower() or "quit" in val.lower()):
                print("STRING '%s' at %s" % (val, d.getAddress()))
                count += 1
        except Exception:
            pass
        if count > 50:
            break
run()
