def run():
    listing = currentProgram.getListing()
    data_it = listing.getDefinedData(True)
    keywords = ["mine", "jungle", "temple", "hell", "ice cave", "ice caves", "olmec", "yama", "world "]
    count = 0
    for d in data_it:
        try:
            val = d.getValue()
            if isinstance(val, str):
                low = val.lower()
                for kw in keywords:
                    if kw in low:
                        print("STRING '%s' at %s" % (val, d.getAddress()))
                        count += 1
                        break
        except Exception:
            pass
        if count > 100:
            break
    print("total matches: %d" % count)

run()
