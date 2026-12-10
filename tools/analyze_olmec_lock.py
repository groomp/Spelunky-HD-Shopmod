import pickle

with open("tools/olmec_lock_snapshots.bin", "rb") as f:
    snapshots = pickle.load(f)

print("num snapshots:", len(snapshots))
print("screen_state over time:", [s[3] for s in snapshots])

# Find byte offsets in gs_blob that change monotonically (steadily
# increasing or decreasing) across most of the sequence - a real timer,
# unlike noisy gameplay values that jump around randomly.
def find_monotonic(blobs, label):
    if not blobs or not all(blobs):
        print("(no usable %s blobs)" % label)
        return
    length = min(len(b) for b in blobs)
    n = len(blobs)
    candidates = []
    for off in range(0, length - 3):
        vals = [int.from_bytes(b[off:off+4], "little", signed=True) for b in blobs]
        diffs = [vals[i+1] - vals[i] for i in range(n - 1)]
        nonzero = [d for d in diffs if d != 0]
        if len(nonzero) < 3:
            continue
        increasing = all(d >= 0 for d in diffs)
        decreasing = all(d <= 0 for d in diffs)
        if increasing or decreasing:
            # also require it actually changes meaningfully, not just +/-1 noise at a static value
            if abs(vals[-1] - vals[0]) >= 3:
                candidates.append((off, vals))
    print("%s: %d monotonic int32 candidates" % (label, len(candidates)))
    for off, vals in candidates[:40]:
        print("  +0x%x: %s" % (off, vals))

gs_blobs = [s[1] for s in snapshots]
cam_blobs = [s[2] for s in snapshots]
find_monotonic(gs_blobs, "global_state window (full)")
find_monotonic(cam_blobs, "camera object window (full)")

# Focus on the segment from the screen_state blip onward (index 12 to
# end) - the transition actually happened mid-capture, not at t=0, so a
# full-sequence monotonic search misses anything that only moves after it.
print()
print("=== segment from index 12 onward ===")
find_monotonic(gs_blobs[12:], "global_state window (post-blip)")
find_monotonic(cam_blobs[12:], "camera object window (post-blip)")

