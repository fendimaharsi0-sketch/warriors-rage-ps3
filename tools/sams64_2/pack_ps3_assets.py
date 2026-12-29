#!/usr/bin/env python3
"""
Pre-process unpacked sams64_2 / hng64 ROMs into flat, PS3-ready binary assets.

Eliminates startup interleaving and the 64 MB temporary hng64_reorder() spike on PS3,
so the PS3 runtime can stream scrtile.bin / sprtile.bin / cartrom.bin through compact
LRU caches while staying comfortably inside PS3's 256 MB XDR RAM budget.

Usage:
    python tools/sams64_2/pack_ps3_assets.py --roms roms --out build/ps3_pkg/USRDIR/roms
"""
import argparse
import os
import shutil
import struct
import sys


def read_all(path):
    if not os.path.isfile(path):
        sys.exit(f"error: missing ROM file: {path}")
    with open(path, "rb") as f:
        return f.read()


def write_all(path, data):
    os.makedirs(os.path.dirname(path), exist_ok=True)
    with open(path, "wb") as f:
        f.write(data)
    print(f"  wrote {path} ({len(data) / 1048576:.2f} MB)")


def load_interleaved(buf, path, offset, stride):
    d = read_all(path)
    buf[offset:offset + len(d) * stride:stride] = d


def hng64_reorder(r):
    # Matches video.cpp hng64_reorder(): two 4bpp tiles share each 8bpp tile; place adjacent.
    tilesize = 4 * 8
    half = len(r) // 2
    out = bytearray(len(r))
    for i in range(0, half, tilesize):
        out[i * 2 + tilesize:i * 2 + tilesize * 2] = r[i:i + tilesize]
        out[i * 2:i * 2 + tilesize] = r[i + half:i + half + tilesize]
    return out


def pack_cartrom(sams_dir, out_dir):
    # 32 MB big-endian 32-bit words (matches hw.cpp cart loader: h << 16 | l)
    pairs = [
        ("005pr01a.81", "005pr02a.82"),
        ("005pr03a.83", "005pr04a.84"),
        ("005pr05a.85", "005pr06a.86"),
        ("005pr07a.87", "005pr08a.88"),
    ]
    out_path = os.path.join(out_dir, "cartrom.bin")
    os.makedirs(os.path.dirname(out_path), exist_ok=True)
    total = 0
    with open(out_path, "wb") as f:
        for lo_name, hi_name in pairs:
            lo = read_all(os.path.join(sams_dir, lo_name))
            hi = read_all(os.path.join(sams_dir, hi_name))
            n = len(lo) // 2
            chunk = bytearray(n * 4)
            # Each pair: hi[2i+1], hi[2i], lo[2i+1], lo[2i] -> big-endian 32-bit word (h<<16 | l)
            chunk[0::4] = hi[1::2]
            chunk[1::4] = hi[0::2]
            chunk[2::4] = lo[1::2]
            chunk[3::4] = lo[0::2]
            f.write(chunk)
            total += len(chunk)
    print(f"  wrote {out_path} ({total / 1048576:.2f} MB)")


def pack_scrtile(sams_dir, out_dir):
    raw = bytearray(0x4000000)
    load_interleaved(raw, os.path.join(sams_dir, "005sc01a.97"), 0x0000000, 2)
    load_interleaved(raw, os.path.join(sams_dir, "005sc02a.99"), 0x0000001, 2)
    load_interleaved(raw, os.path.join(sams_dir, "005sc05a.98"), 0x1000000, 2)
    load_interleaved(raw, os.path.join(sams_dir, "005sc06a.100"), 0x1000001, 2)
    load_interleaved(raw, os.path.join(sams_dir, "005sc03a.101"), 0x2000000, 2)
    load_interleaved(raw, os.path.join(sams_dir, "005sc04a.103"), 0x2000001, 2)
    load_interleaved(raw, os.path.join(sams_dir, "005sc07a.102"), 0x3000000, 2)
    load_interleaved(raw, os.path.join(sams_dir, "005sc08a.104"), 0x3000001, 2)
    reordered = hng64_reorder(raw)
    write_all(os.path.join(out_dir, "scrtile.bin"), reordered)


def pack_sprtile(sams_dir, out_dir):
    raw = bytearray(0x4000000)
    sp = [
        "005sp01a.105", "005sp02a.109", "005sp03a.113", "005sp04a.117",
        "005sp05a.106", "005sp06a.110", "005sp07a.114", "005sp08a.118",
    ]
    for i, name in enumerate(sp):
        load_interleaved(raw, os.path.join(sams_dir, name), (0 if i < 4 else 0x2000000) + (i & 3), 4)
    write_all(os.path.join(out_dir, "sprtile.bin"), raw)


def pack_texturerom(sams_dir, out_dir):
    out_path = os.path.join(out_dir, "texturerom.bin")
    tx = ["005tx01a.1", "005tx02a.2", "005tx03a.3", "005tx04a.4"]
    total = 0
    with open(out_path, "wb") as f:
        for name in tx:
            d = read_all(os.path.join(sams_dir, name))
            f.write(d)
            total += len(d)
    print(f"  wrote {out_path} ({total / 1048576:.2f} MB)")


def pack_vertsrom(sams_dir, out_dir):
    # Big-endian uint16 array matching video3d.cpp m_vertsrom layout (0x1800000 bytes).
    vt = [
        "005vt01a.17", "005vt02a.18", "005vt03a.19",
        "005vt04a.20", "005vt05a.21", "005vt06a.22",
    ]
    out = bytearray(0x1800000)
    for g in range(2):
        for c in range(3):
            v = read_all(os.path.join(sams_dir, vt[g * 3 + c]))
            # Input chip words are LE uint16; output array is BE uint16 with stride 3 words (6 bytes).
            base = (g * 0x600000 + c) * 2
            out[base:base + (len(v) // 2) * 6:6] = v[1::2]
            out[base + 1:base + (len(v) // 2) * 6:6] = v[0::2]
    write_all(os.path.join(out_dir, "vertsrom.bin"), out)


def pack_soundrom(sams_dir, out_dir):
    out_path = os.path.join(out_dir, "soundrom.bin")
    sd = ["005sd01a.77", "005sd02a.78", "005sd03a.79", "005sd04a.80"]
    total = 0
    with open(out_path, "wb") as f:
        for name in sd:
            d = read_all(os.path.join(sams_dir, name))
            f.write(d)
            total += len(d)
    print(f"  wrote {out_path} ({total / 1048576:.2f} MB)")


def copy_hng64(hng_dir, out_dir):
    dst = os.path.join(out_dir, "hng64")
    os.makedirs(dst, exist_ok=True)
    needed = ["brom1.bin", "bios_us.bin", "bios_export.bin", "bios_korea.bin", "tmp87ph40an.bin"]
    for name in needed:
        src = os.path.join(hng_dir, name)
        if os.path.isfile(src):
            shutil.copy2(src, os.path.join(dst, name))
            print(f"  copied hng64/{name} ({os.path.getsize(src) / 1024:.1f} KB)")
        else:
            print(f"  WARNING: optional/bios file missing: {src}")


def main():
    ap = argparse.ArgumentParser()
    ap.add_argument("--roms", required=True, help="Unpacked roms/ directory")
    ap.add_argument("--out", required=True, help="Output PS3 asset directory (e.g. build/ps3_pkg/USRDIR/roms)")
    a = ap.parse_args()

    sams_dir = os.path.join(a.roms, "sams64_2")
    hng_dir = os.path.join(a.roms, "hng64")
    out_sams = os.path.join(a.out, "sams64_2")
    os.makedirs(out_sams, exist_ok=True)

    print("Packing PS3-ready assets (big-endian flat layout)...")
    pack_cartrom(sams_dir, out_sams)
    pack_scrtile(sams_dir, out_sams)
    pack_sprtile(sams_dir, out_sams)
    pack_texturerom(sams_dir, out_sams)
    pack_vertsrom(sams_dir, out_sams)
    pack_soundrom(sams_dir, out_sams)
    copy_hng64(hng_dir, a.out)
    print("OK: PS3 assets ready at", a.out)


if __name__ == "__main__":
    main()
