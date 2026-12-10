# Better background removal than remove_bg.py: that one did a hard
# flood-fill cutoff (fully opaque or fully transparent, nothing between),
# which leaves a visible white fringe wherever the original image had
# antialiased edge pixels that blend the subject color with the white
# background - those pixels weren't white enough to be flood-filled, so
# they stayed fully opaque *with their white-contaminated color intact*.
#
# This instead: flood-fills a generous "near-white" region (including the
# antialiased fringe) to find which pixels are background-connected, then
# for pixels in a thin band just inside that region, computes a soft
# alpha from how close to white they are and un-mixes ("decontaminates")
# the white out of their color using straight alpha-compositing math:
# observed = alpha*true_color + (1-alpha)*white  =>  true_color =
# (observed - (1-alpha)*white) / alpha.
import sys
from collections import deque
from PIL import Image


def process(path, out_path, flood_threshold=60, white=(255, 255, 255)):
    im = Image.open(path).convert("RGBA")
    w, h = im.size
    px = im.load()
    wr, wg, wb = white

    def dist_from_white(p):
        r, g, b = p[0], p[1], p[2]
        return ((wr - r) ** 2 + (wg - g) ** 2 + (wb - b) ** 2) ** 0.5

    MAX_DIST = (255.0 ** 2 * 3) ** 0.5

    bg = bytearray(w * h)  # 1 = background-connected
    visited = bytearray(w * h)
    q = deque()

    def consider(x, y):
        idx = y * w + x
        if visited[idx]:
            return
        visited[idx] = 1
        if dist_from_white(px[x, y]) <= flood_threshold:
            bg[idx] = 1
            q.append((x, y))

    for x in range(w):
        consider(x, 0)
        consider(x, h - 1)
    for y in range(h):
        consider(0, y)
        consider(w - 1, y)

    while q:
        x, y = q.popleft()
        for dx, dy in ((1, 0), (-1, 0), (0, 1), (0, -1)):
            nx, ny = x + dx, y + dy
            if 0 <= nx < w and 0 <= ny < h:
                consider(nx, ny)

    for y in range(h):
        for x in range(w):
            idx = y * w + x
            if not bg[idx]:
                continue
            r, g, b, a = px[x, y]
            d = dist_from_white((r, g, b))
            # alpha_norm: 0 at pure white, ramps to 1 by flood_threshold*2.5
            # (comfortably past the flood cutoff, so the whole antialiased
            # ramp gets a smooth alpha instead of a hard edge)
            ramp = flood_threshold * 2.5
            alpha_norm = min(1.0, d / ramp)
            if alpha_norm <= 0.0:
                px[x, y] = (0, 0, 0, 0)
                continue
            # decontaminate: solve for true_color given observed = alpha*true + (1-alpha)*white
            nr = (r - (1 - alpha_norm) * wr) / alpha_norm
            ng = (g - (1 - alpha_norm) * wg) / alpha_norm
            nb = (b - (1 - alpha_norm) * wb) / alpha_norm
            nr = max(0, min(255, int(round(nr))))
            ng = max(0, min(255, int(round(ng))))
            nb = max(0, min(255, int(round(nb))))
            px[x, y] = (nr, ng, nb, int(round(alpha_norm * 255)))

    im.save(out_path)
    print("saved", out_path, im.size)


if __name__ == "__main__":
    process(sys.argv[1], sys.argv[2])
