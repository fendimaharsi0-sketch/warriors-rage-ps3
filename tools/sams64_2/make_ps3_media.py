#!/usr/bin/env python3
"""Generate clean placeholder ICON0.PNG (320x176) and PIC1.PNG (1920x1080) using stdlib only."""
import os
import struct
import sys
import zlib


def write_png(path, w, h, row_fn):
    def chunk(tag, data):
        c = tag + data
        return struct.pack(">I", len(data)) + c + struct.pack(">I", zlib.crc32(c) & 0xFFFFFFFF)

    raw = bytearray()
    for y in range(h):
        raw.append(0)
        raw.extend(row_fn(y))
    ihdr = struct.pack(">IIBBBBB", w, h, 8, 2, 0, 0, 0)
    png = b"\x89PNG\r\n\x1a\n" + chunk(b"IHDR", ihdr) + chunk(b"IDAT", zlib.compress(bytes(raw), 6)) + chunk(b"IEND", b"")
    os.makedirs(os.path.dirname(path), exist_ok=True)
    with open(path, "wb") as f:
        f.write(png)
    print(f"  wrote {path} ({w}x{h}, {len(png) / 1024:.1f} KB)")


def make_icon(path):
    w, h = 320, 176
    def row(y):
        out = bytearray(w * 3)
        t = y / (h - 1)
        r0 = int(18 + 75 * (1 - t))
        g0 = int(10 + 18 * (1 - t))
        b0 = int(20 + 25 * t)
        border = (y < 4 or y >= h - 4)
        for x in range(w):
            if border or x < 4 or x >= w - 4:
                r, g, b = 210, 165, 55
            elif 12 < y < 16 and 20 < x < 300:
                r, g, b = 200, 45, 40
            elif 160 < y < 164 and 20 < x < 300:
                r, g, b = 200, 45, 40
            else:
                # Subtle diagonal crimson slash accent
                d = abs((x - 160) * 0.55 + (y - 88))
                if d < 18:
                    r, g, b = min(255, r0 + 120), min(255, g0 + 20), b0
                elif d < 22:
                    r, g, b = 230, 185, 70
                else:
                    r, g, b = r0, g0, b0
            i = x * 3
            out[i] = r; out[i + 1] = g; out[i + 2] = b
        return out
    write_png(path, w, h, row)


def make_pic1(path):
    w, h = 1920, 1080
    def row(y):
        t = y / (h - 1)
        r = int(14 + 52 * (1 - t))
        g = int(8 + 12 * (1 - t))
        b = int(18 + 20 * t)
        return bytes([r, g, b]) * w
    write_png(path, w, h, row)


def copy_or_resize_asset(src, dst, target_size):
    """Use custom PNG from repo root if present (resize to exact XMB spec if Pillow is available)."""
    if not os.path.isfile(src):
        return False
    os.makedirs(os.path.dirname(dst), exist_ok=True)
    try:
        from PIL import Image
        im = Image.open(src).convert("RGB")
        if im.size != target_size:
            im = im.resize(target_size, Image.Resampling.LANCZOS)
        im.save(dst, "PNG", optimize=True)
        print(f"  wrote {dst} from {os.path.basename(src)} ({im.size[0]}x{im.size[1]}, {os.path.getsize(dst) / 1024:.1f} KB)")
    except Exception:
        import shutil
        shutil.copy2(src, dst)
        print(f"  copied {dst} from {os.path.basename(src)} ({os.path.getsize(dst) / 1024:.1f} KB)")
    return True


def main():
    out_dir = sys.argv[1] if len(sys.argv) > 1 else "build/ps3_pkg"
    root = os.path.abspath(os.path.join(os.path.dirname(__file__), "..", ".."))
    icon_dst = os.path.join(out_dir, "ICON0.PNG")
    pic1_dst = os.path.join(out_dir, "PIC1.PNG")
    if not copy_or_resize_asset(os.path.join(root, "icon.png"), icon_dst, (320, 176)):
        make_icon(icon_dst)
    if not copy_or_resize_asset(os.path.join(root, "bg.png"), pic1_dst, (1920, 1080)):
        make_pic1(pic1_dst)


if __name__ == "__main__":
    main()
