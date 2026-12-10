# Read-only diagnostic: grabs a screenshot of the Spelunky window via
# PrintWindow (PW_RENDERFULLCONTENT) so we can see exactly what's on
# screen right now without touching any game state.
import ctypes
import ctypes.wintypes
import sys

user32 = ctypes.windll.user32
gdi32 = ctypes.windll.gdi32

PW_RENDERFULLCONTENT = 0x00000002


def find_window():
    result = []

    def cb(hwnd, lparam):
        length = user32.GetWindowTextLengthW(hwnd)
        if length > 0:
            buf = ctypes.create_unicode_buffer(length + 1)
            user32.GetWindowTextW(hwnd, buf, length + 1)
            if "spelunky" in buf.value.lower():
                result.append(hwnd)
        return True

    WNDENUMPROC = ctypes.WINFUNCTYPE(ctypes.c_bool, ctypes.c_void_p, ctypes.c_void_p)
    user32.EnumWindows(WNDENUMPROC(cb), 0)
    return result[0] if result else None


hwnd = find_window()
if not hwnd:
    print("Spelunky window not found")
    sys.exit(1)

rect = ctypes.wintypes.RECT()
user32.GetClientRect(hwnd, ctypes.byref(rect))
w, h = rect.right - rect.left, rect.bottom - rect.top

hdc_window = user32.GetDC(hwnd)
hdc_mem = gdi32.CreateCompatibleDC(hdc_window)
hbitmap = gdi32.CreateCompatibleBitmap(hdc_window, w, h)
gdi32.SelectObject(hdc_mem, hbitmap)

user32.PrintWindow(hwnd, hdc_mem, PW_RENDERFULLCONTENT)

# save as BMP
class BITMAPFILEHEADER(ctypes.Structure):
    _pack_ = 2
    _fields_ = [("bfType", ctypes.c_ushort), ("bfSize", ctypes.c_uint32),
                ("bfReserved1", ctypes.c_ushort), ("bfReserved2", ctypes.c_ushort),
                ("bfOffBits", ctypes.c_uint32)]


class BITMAPINFOHEADER(ctypes.Structure):
    _fields_ = [("biSize", ctypes.c_uint32), ("biWidth", ctypes.c_int32),
                ("biHeight", ctypes.c_int32), ("biPlanes", ctypes.c_ushort),
                ("biBitCount", ctypes.c_ushort), ("biCompression", ctypes.c_uint32),
                ("biSizeImage", ctypes.c_uint32), ("biXPelsPerMeter", ctypes.c_int32),
                ("biYPelsPerMeter", ctypes.c_int32), ("biClrUsed", ctypes.c_uint32),
                ("biClrImportant", ctypes.c_uint32)]


bmi = BITMAPINFOHEADER()
bmi.biSize = ctypes.sizeof(BITMAPINFOHEADER)
bmi.biWidth = w
bmi.biHeight = -h  # top-down
bmi.biPlanes = 1
bmi.biBitCount = 32
bmi.biCompression = 0

buf_size = w * h * 4
buf = ctypes.create_string_buffer(buf_size)
gdi32.GetDIBits(hdc_mem, hbitmap, 0, h, buf, ctypes.byref(bmi), 0)

fh = BITMAPFILEHEADER()
fh.bfType = 0x4D42
fh.bfOffBits = ctypes.sizeof(BITMAPFILEHEADER) + ctypes.sizeof(BITMAPINFOHEADER)
fh.bfSize = fh.bfOffBits + buf_size

out_path = sys.argv[1] if len(sys.argv) > 1 else "screenshot_game.bmp"
with open(out_path, "wb") as f:
    f.write(bytes(fh))
    f.write(bytes(bmi))
    f.write(buf.raw)

gdi32.DeleteObject(hbitmap)
gdi32.DeleteDC(hdc_mem)
user32.ReleaseDC(hwnd, hdc_window)
print("saved", out_path, w, h)
