# Licenses

This repository contains **no game ROMs, BIOS files, extracted assets, or copyrighted artwork**.
*Samurai Shodown 64*, *Samurai Spirits* (including *Warriors Rage* / *Asura Zanmaden*), and
*Hyper Neo Geo 64* are trademarks of SNK Corporation. *PlayStation 3* is a trademark of Sony
Interactive Entertainment. This is an unofficial fan project not affiliated with SNK or Sony.

**Warriors Rage PS3** is a derivative of [SamuRecomp 2](https://github.com/nnnns75/samourai-64---2-warriors-rage-)
and [ReBuriki](https://github.com/QuietClubGames/ReBuriki) (MIT). Original copyright notices are
retained as required by the MIT license, and the new PlayStation 3 port code is released under
the same MIT license (see [LICENSE](LICENSE)).

## Project Code (MIT License)

Everything not listed under third-party / ported components below is licensed under the **MIT License**:

- `recomp/runtime/platform/ps3/*` (RSX GPU backend, Quick Menu, BYOG installer/DEFLATE/CRC-32/ZIP, audio, input, async logger, SPU loaders, entry point)
- `recomp/runtime/platform/ps3/shaders/*` (HNG64 RSX NV40 shaders)
- `tools/sams64_2/build_ps3_pkg.py`, `build_spu.py`, `embed_rsx_shaders.py`, `make_ps3_media.py`, `pack_ps3_assets.py`
- Upstream SamuRecomp 2 / ReBuriki runtime modifications not derived from MAME

Copyright notices:

    Copyright (c) 2026 The ReBuriki project
    Copyright (c) 2026 The SamuRecomp contributors
    Copyright (c) 2026 Warriors Rage PS3 contributors (fendimaharsi0-sketch)

Full MIT license text: [LICENSE](LICENSE).

## Code Ported from MAME

These files (and their Cell SPU derivative ports) are derived from parts of [MAME](https://www.mamedev.org/)
and retain their original MAME licenses:

| Files (under `recomp/runtime/`) | From MAME | License |
| --- | --- | --- |
| `video.cpp`, `video3d.cpp`, `hw.cpp`, `sound.cpp`, `io_board.cpp`, `input.cpp`, `hd3d.cpp` (hardware logic), and `platform/ps3/spu/spu_video3d.cpp` | `src/mame/snk/hng64*.cpp`, `hng64*.ipp` (David Haywood, Angelo Salese, ElSemi, Andrew Gardner, Andrew Zaferakis) | LGPL-2.1-or-later ([`licenses/LGPL-2.1.txt`](licenses/LGPL-2.1.txt)) |
| `video3d.cpp` / `spu_video3d.cpp` (triangle setup and clipping) | `src/devices/video/poly.h` (Ville Linde, Aaron Giles) | BSD-3-Clause ([`licenses/BSD-3-Clause.txt`](licenses/BSD-3-Clause.txt)) |
| `l7a1045.cpp`, `l7a1045.h`, `platform/ps3/spu/spu_l7a1045.cpp` | `src/devices/sound/l7a1045_l6028_dsp_a.cpp` (R. Belmont, O. Galibert) | BSD-3-Clause ([`licenses/BSD-3-Clause.txt`](licenses/BSD-3-Clause.txt)) |
| `audiocpu/*`, `platform/ps3/spu/spu_v53a.cpp` | `src/devices/cpu/nec/*` (Bryan McPhail, Patrick Mackinlay) and `src/devices/machine/` pic8259, pit8253, am9517a | BSD-3-Clause ([`licenses/BSD-3-Clause.txt`](licenses/BSD-3-Clause.txt)) |
| `iomcu/*`, `platform/ps3/spu/spu_tlcs870*.cpp` | `src/devices/cpu/tlcs870/*` (David Haywood) | BSD-3-Clause ([`licenses/BSD-3-Clause.txt`](licenses/BSD-3-Clause.txt)) |

All source code corresponding to LGPL-2.1-or-later components is provided in full in this repository,
including instructions to rebuild from source (`tools/sams64_2/`). Note that if you redistribute
pre-compiled `.pkg` binaries built from this repository, you remain responsible for complying with
LGPL-2.1 §4 / §6 (providing complete corresponding source code and attribution notices).

## Other Third-Party Parts & References

| Part | License / Attribution |
| --- | --- |
| `recomp/runtime/frontend/*` (adapted from ReLayer) | MIT ([`licenses/ReLayer-MIT.txt`](licenses/ReLayer-MIT.txt)), Copyright (c) 2026 The ReLayer project |
| `recomp.h` & N64Recomp translator (used at build time) | MIT ([`licenses/N64Recomp-MIT.txt`](licenses/N64Recomp-MIT.txt)), Copyright (c) 2024 Wiseguy |
| `platform/ps3/shaders/hng64_post.*` (240p CRT post shader reference) | Adapted with reference to `outrunners-ps3` & `another_pcsx_rearmed_for_ps3` |
| Widescreen camera detection & HUD edge-shift logic | Referenced from `ReSho64-2` |
| **PSL1GHT / ps3dev** | Open-source PS3 homebrew SDK (BSD/MIT-style, linked at build time) |

## Bring Your Own Game (BYOG) Notice

Users must legally obtain their own arcade ROM dumps (`sams64_2.zip` and `hng64.zip`).
Do not attach ROMs, BIOS dumps, extracted `.bin` assets, or copyrighted game artwork to issues,
pull requests, or public releases.
