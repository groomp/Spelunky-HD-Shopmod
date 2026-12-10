import pickle

with open("tools/olmec_watch_snapshots.bin", "rb") as f:
    snapshots = pickle.load(f)

ts = [s[0] for s in snapshots]
gs_blobs = [s[1] for s in snapshots]
cam_blobs = [s[2] for s in snapshots]
player_blobs = [s[3] for s in snapshots]
screen_states = [s[4] for s in snapshots]

# Find where screen_state returns to 0 after the initial Loading blip -
# that's roughly where the real-time cutscene/lock window begins.
first_trigger = next(i for i, v in enumerate(screen_states) if v != 0)
back_to_running = next(i for i in range(first_trigger, len(screen_states)) if screen_states[i] == 0)
print("trigger idx=%d (t=%.2f), back to Running idx=%d (t=%.2f)" % (
    first_trigger, ts[first_trigger], back_to_running, ts[back_to_running]))

# analysis window: from back_to_running to +15s
window_end_t = ts[back_to_running] + 15.0
window = [i for i in range(back_to_running, len(ts)) if ts[i] <= window_end_t]
print("analysis window: idx %d..%d (t=%.2f..%.2f), %d samples" % (
    window[0], window[-1], ts[window[0]], ts[window[-1]], len(window)))


def find_monotonic(blobs, label, min_change=3, dtype_size=4):
    usable = [blobs[i] for i in window]
    if not usable or not all(usable):
        print("(no usable %s blobs in window)" % label)
        return
    length = min(len(b) for b in usable)
    n = len(usable)
    candidates = []
    for off in range(0, length - dtype_size + 1):
        vals = [int.from_bytes(b[off:off+dtype_size], "little", signed=True) for b in usable]
        diffs = [vals[i+1] - vals[i] for i in range(n - 1)]
        nonzero = [d for d in diffs if d != 0]
        if len(nonzero) < 5:
            continue
        increasing = all(d >= 0 for d in diffs)
        decreasing = all(d <= 0 for d in diffs)
        if (increasing or decreasing) and abs(vals[-1] - vals[0]) >= min_change:
            candidates.append((off, vals[0], vals[-1], vals))
    print("%s: %d monotonic candidates (size=%d)" % (label, len(candidates), dtype_size))
    for off, v0, v1, vals in candidates[:30]:
        # print compressed: just show value at a handful of time points
        sample_idxs = [0, n//4, n//2, 3*n//4, n-1]
        compressed = [vals[i] for i in sample_idxs]
        print("  +0x%x: %d -> %d  samples=%s" % (off, v0, v1, compressed))


find_monotonic(gs_blobs, "global_state window", dtype_size=4)
find_monotonic(cam_blobs, "camera object window", dtype_size=4)
find_monotonic(player_blobs, "player entity window", dtype_size=4)
print()
find_monotonic(gs_blobs, "global_state window (1-byte)", dtype_size=1)
find_monotonic(player_blobs, "player entity window (1-byte)", dtype_size=1)
