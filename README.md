<div align="center">

<img src="docs/images/warriors-rage-banner.jpg" alt="Warriors Rage PS3" width="100%">

# Warriors Rage PS3

**Native PlayStation 3 port of *Samurai Shodown 64: Warriors Rage* (`sams64_2`).**<br>
Static MIPS-to-C recompilation of SNK's 1998 Hyper Neo Geo 64 arcade fighter, optimized for **Cell BE (PPU + 3 SPEs) + RSX GPU**

**59.9 FPS · 2x Hybrid Resolution · True 16:9 Widescreen · 240p CRT Filters · BYOG Installer**

Based on [SamuRecomp 2](https://github.com/nnnns75/samourai-64---2-warriors-rage-) · [Screenshots](#screenshots) · [Build](#build-from-source) · [BYOG Setup](#byog-setup-bring-your-own-game) · [Controls](#controls) · [Credits](#credits-and-licenses)

</div>

> [!IMPORTANT]
> **This repository does NOT contain any copyrighted game ROMs, BIOS files, extracted assets.**
> You must supply your own legally dumped MAME ROM sets: **`sams64_2.zip`** and **`hng64.zip`**.
> The distributable `.pkg` built with `--byog` contains **zero ROM bytes** — assets are verified by exact `(size, CRC-32)` and extracted directly on your PS3 from `/dev_hdd0/ROMS` or USB storage.

---

## Screenshots

<img src="docs/images/warriors-rage-collage.jpg" alt="Warriors Rage PS3 gameplay" width="100%">

---

## Features

- **Good Performance on Real PS3 Hardware** (`1920×1080` HDMI output, tested on CFW PS3):
  - **2x Hybrid Resolution** (`1024×896` output / **`1024×1024` 3D**, 2D kept razor-sharp at native 1×): **59.9 FPS**.
  - **True 16:9 Widescreen** (arena fights only, ported from ReSho64-2): expanded 3D FOV, widened SPU frustum, extended ROZ/scroll tilemap wings, un-stretched sprites, edge-shifted HUD (`±85` arcade px), automatic **4:3 pillarbox** on title/select/story/service menus — **59.9 FPS** (`flip med 3.80 ms`).
  - **240p Consumer CRT Post-Processing Filters**: `OFF`, `SCANLINE`, `CRT-FLAT`, `CRT-CURVE` (`hng64_post.fcg`, auto-locked to `1X (CRT LOCK)` for  **59.9 FPS**).
- **On-PS3 BYOG Installer (`ps3_byog.cpp`)**:
  - Zero-dependency pure-C++ **RFC 1951 DEFLATE** decompressor + **IEEE CRC-32** + **ZIP** reader built right into the PS3 executable (PowerPC Big-Endian safe).
  - Automatically scans internal HDD (`/dev_hdd0/ROMS`, `/dev_hdd0/roms`) and USB drives (`/dev_usb000`–`/dev_usb007`).
  - Accepts standard `.zip` archives (including merged sets, matched strictly by size + CRC-32) **or** loose unpacked ROM files.
  - After first extraction into `/dev_hdd0/game/SAMS642WR/USRDIR/roms/`, **no `.zip` files or USB drive are needed anymore**.
- **English Quick Menu (`SELECT + START`)**:
  - `RESOLUTION`: `1X (512X448)` / `2X (1024X896)` (auto-shows `1X (CRT LOCK)` when CRT is enabled)
  - `CRT FILTER`: `OFF` / `SCANLINE` / `CRT-FLAT` / `CRT-CURVE`
  - `ASPECT`: `4:3` / `16:9 WIDE`
  - `SERVICE MENU`: opens arcade Test/NVRAM configuration (`EXIT` cleanly cold-relaunches via non-NPDRM `REBOOT.SELF`)
  - `EXIT GAME`: clean shutdown across all PPU/SPU/Audio/RSX threads (`~16 ms`)
- **Audio**:
  - Autonomous async `L7A1045` DSP on **Cell SPU 1** (`dsp=0.0 ms/f` on PPU), normalized output (`3.0×` + soft limiter), LV2 wall-clock feed-forward time-stretching.
- **Zero-Stall Async Logging**:
  - Double-buffered `2×64 KB` background LV2 writer thread (`samu_log_io`) writing `/dev_hdd0/game/SAMS642WR/USRDIR/samurecomp_ps3.log` with debounced NVRAM saves.

---

## Hardware Load Mapping (Cell BE + RSX)

| Hardware Unit | Workload |
|---|---|
| **PPU Thread 0** | Recompiled MIPS R4300i (`funcs_*.c`, `-O2`), full 32 MB `cartrom.bin` in XDR RAM, sprite gather, RSX command submission |
| **PPU Thread 1** | `NEC V53A` Sound CPU (optimized inline dispatch & `__builtin_bswap16` memory access, ~`15.0 ms/f` in heavy fights) |
| **Cell SPU 0 (SPE 0)** | `TLCS-870` 8 MHz I/O MCU (table-driven 256-entry dispatch, `-O3`, `w=0.0 ms/f`) |
| **Cell SPU 1 (SPE 1)** | Autonomous async `L7A1045` audio DSP (Chamberlin filter, 128 KB RAM mirror, timestamped queue) |
| **Cell SPU 2 (SPE 2)** | Autonomous async HNG64 3D geometry pipeline (transform, backface cull, lighting, W-clip, `1.35×` wide X frustum, DMA 112 B tris) |
| **RSX NV40 GPU** | 100% 2D ROZ tilemaps, 16×16 sprites, specialized 3D fragment shaders, 144 MB GDDR3 resident GFX ROMs, hybrid composite, 240p CRT post-processing, overlay & Quick Menu |

---

## BYOG Setup (Bring Your Own Game)

1. Install **`samurecomp2-ps3-byog.pkg`** via **Package Manager** on your CFW/HEN PS3.
2. Copy your legally owned **`sams64_2.zip`** and **`hng64.zip`** (or extracted loose ROM files) into **any** of these folders:
   - Internal HDD: `/dev_hdd0/ROMS/` or `/dev_hdd0/roms/` (or `/dev_hdd0/game/SAMS642WR/USRDIR/roms_zip/`)
   - USB drive: `/dev_usb000/ROMS/` .. `/dev_usb007/ROMS/` (root or `/roms/` also supported)
3. Launch **Samurai Shodown 64 2: Warriors Rage** from XMB.
   - On first run, the built-in installer scans HDD/USB, verifies all **38 game ROMs + HNG64 BIOS/MCU ROMs** by CRC-32, builds the flat big-endian PS3 assets in `/dev_hdd0/game/SAMS642WR/USRDIR/roms/`, and boots straight into the game.
   - Once complete, you can remove the USB drive or delete the `.zip` files if you wish.

---

## Controls

| PS3 DualShock 3 | Arcade (`sams64_2`) |
|---|---|
| D-Pad / Left Stick | Joystick (Up / Down / Left / Right) |
| Square / Triangle / Cross / Circle | A / B / C / D |
| L1 / R1 | C / D (shortcuts) |
| Start | Start |
| Select | Coin |
| **Select + Start** | **Quick Menu** (Resolution, CRT, Aspect, Service Menu, Exit) |
| Select + L1 / Select + R1 | Service / Test button |
| **L3 + R3** | Toggle Performance Debug Overlay (default OFF) |

---

## Build From Source

Requires Docker with the PSL1GHT / `ps3dev` toolchain (`ppu-g++` 13.2.0, `spu-g++` 9.5.0, `cgcomp`, `make_self_npdrm`, `make_self`, `pkg.py`) and your own ROMs to run the local MIPS-to-C translation step (`recomp/generated/`).

```bash
# 1. Unpack ROMs and translate MIPS program to C (see docs/BUILD.md)
python3 tools/sams64_2/unpack_roms_sams64_2.py --fork . --game sams64_2.zip --bios hng64.zip
python3 tools/sams64_2/translate_sams64_2.py ...

# 2. Optional: place your own XMB artwork in repo root before packaging
#    icon.png (320x176 PNG) and bg.png (1920x1080 or 1280x720 PNG)

# 3. Compile SPU modules, RSX shaders, and clean ROM-free BYOG .pkg inside Docker
python3 tools/sams64_2/embed_rsx_shaders.py
python3 tools/sams64_2/build_spu.py
python3 tools/sams64_2/build_ps3_pkg.py --byog
# Output: build/samurecomp2-ps3-byog.pkg (~6.7 MB with custom art, ~4.1 MB with placeholder art)
```

> **Note:** Both `USRDIR/EBOOT.BIN` (NPDRM) and `USRDIR/REBOOT.SELF` (non-NPDRM, used by Service Menu `EXIT` reboot via `sysProcessExitSpawn2`) are packaged automatically by `build_ps3_pkg.py`.

---

## Credits and Licenses

- **Upstream [SamuRecomp 2](https://github.com/nnnns75/samourai-64---2-warriors-rage-)** — core *Samurai Shodown 64: Warriors Rage* static recompilation.
- **[ReBuriki](https://github.com/QuietClubGames/ReBuriki)** (MIT) by QuietClubGames — Hyper Neo Geo 64 runtime & tooling.
- **ReSho64-2** — reference for true 16:9 widescreen camera detection (`video3d_arena()`) and HUD edge-shift rules.
- **CRT Shader References** — `outrunners-ps3` & `another_pcsx_rearmed_for_ps3` (240p consumer CRT post-processing).
- **[MAME](https://www.mamedev.org/)** — `hng64` hardware reference & I/O firmware wiring (see [LICENSE.md](LICENSE.md) & `licenses/`).
- **[N64Recomp](https://github.com/N64Recomp/N64Recomp)** (MIT) — MIPS static recompiler.
- **PSL1GHT / ps3dev** — open-source PlayStation 3 homebrew SDK.

This is an unofficial fan project and is not affiliated with SNK Corporation.
*Samurai Shodown*, *Samurai Spirits*, and *Hyper Neo Geo 64* are trademarks of SNK Corporation.
