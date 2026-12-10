# Further softens edges on an already-background-removed RGBA image:
# 1. Globally reduces alpha for any pixel close to white (not just ones
#    flood-connected to the border) - catches isolated fringe pixels the
#    original flood fill missed, decontaminating their color the same way.
# 2. Blurs the alpha channel itself (small box blur) so the remaining
#    transition is gradual instead of a hard edge - this is what actually
#    removes a visible white ring, since a sharp alpha cliff next to a
#    light background still reads as a bright outline even with the right
#    colors underneath.
import sys
from PIL import Image, ImageFilter


def feather(path, out_path, white_threshold=110, blur_radius=2):
    im = Image.open(path).convert("RGBA")
    w, h = im.size
    px = im.load()
    white = (255, 255, 255)

    for y in range(h):
        for x in range(w):
            r, g, b, a = px[x, y]
            if a == 0:
                continue
            d = ((255 - r) ** 2 + (255 - g) ** 2 + (255 - b) ** 2) ** 0.5
            if d >= white_threshold:
                continue
            alpha_norm = d / white_threshold
            new_a = min(a, int(round(alpha_norm * 255)))
            if new_a <= 0:
                px[x, y] = (0, 0, 0, 0)
                continue
            an = new_a / 255.0
            nr = max(0, min(255, int(round((r - (1 - an) * white[0]) / an))))
            ng = max(0, min(255, int(round((g - (1 - an) * white[1]) / an))))
            nb = max(0, min(255, int(round((b - (1 - an) * white[2]) / an))))
            px[x, y] = (nr, ng, nb, new_a)

    r, g, b, a = im.split()
    a = a.filter(ImageFilter.GaussianBlur(blur_radius))
    im = Image.merge("RGBA", (r, g, b, a))

    im.save(out_path)
    print("saved", out_path, im.size)


if __name__ == "__main__":
    feather(sys.argv[1], sys.argv[2])
