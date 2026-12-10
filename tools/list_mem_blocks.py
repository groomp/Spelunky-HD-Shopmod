def run():
    mem = currentProgram.getMemory()
    for blk in list(mem.getBlocks()):
        print("%s start=%s end=%s size=%s init=%s" % (
            blk.getName(), blk.getStart(), blk.getEnd(), blk.getSize(), blk.isInitialized()))

run()
