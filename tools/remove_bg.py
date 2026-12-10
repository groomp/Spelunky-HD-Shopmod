import sys
from collections import deque
from PIL import Image


def remove_white_background(path, out_path, threshold=18):
    im = Image.open(path).convert("RGBA")
    w, h = im.size
    px = im.load()

    def is_bg(p):
        r, g, b, a = p
        return (255 - r) <= threshold and (255 - g) <= threshold and (255 - b) <= threshold

    visited = bytearray(w * h)
    q = deque()
    for x in range(w):
        for y in (0, h - 1):
            if not visited[y * w + x] and is_bg(px[x, y]):
                visited[y * w + x] = 1
                q.append((x, y))
    for y in range(h):
        for x in (0, w - 1):
            if not visited[y * w + x] and is_bg(px[x, y]):
                visited[y * w + x] = 1
                q.append((x, y))

    while q:
        x, y = q.popleft()
        px[x, y] = (255, 255, 255, 0)
        for dx, dy in ((1, 0), (-1, 0), (0, 1), (0, -1)):
            nx, ny = x + dx, y + dy
            if 0 <= nx < w and 0 <= ny < h and not visited[ny * w + nx]:
                if is_bg(px[nx, ny]):
                    visited[ny * w + nx] = 1
                    q.append((nx, ny))

    im.save(out_path)
    print("saved", out_path, im.size)


if __name__ == "__main__":
    remove_white_background(sys.argv[1], sys.argv[2])
