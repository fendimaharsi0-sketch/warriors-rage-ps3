#!/usr/bin/env python3
"""
Build SamuRecomp 2 for PlayStation 3 (PSL1GHT) and package a test-ready .pkg inside Docker.

Run inside ghcr.io/fendimaharsi0-sketch/another_pcsx_rearmed_for_ps3:latest:
    python3 tools/sams64_2/build_ps3_pkg.py --fork /build --n64recomp /build/work/N64Recomp
"""
import argparse
import concurrent.futures
import os
import shutil
import subprocess
import sys

TITLE_ID = "SAMS642WR"
CONTENT_ID = f"UP0001-{TITLE_ID}_00-0000000000000001"
TITLE = "Samurai Shodown 64 2: Warriors Rage"

EXCLUDE_RT_FILES = {"main.cpp", "hd3d.cpp", "netplay.cpp", "savestate.cpp"}
SUBDIRS = ["iomcu", "audiocpu", "platform/ps3"]


def run(cmd, **kw):
    print("> " + " ".join(str(c) for c in cmd), flush=True)
    p = subprocess.run(cmd, stdout=subprocess.PIPE, stderr=subprocess.STDOUT, text=True, errors="replace", **kw)
    if p.returncode != 0:
        sys.exit(f"ERROR (rc={p.returncode}):\n{p.stdout[-4000:]}")
    return p.stdout


def main():
    ap = argparse.ArgumentParser()
    ap.add_argument("--fork", default="/build")
    ap.add_argument("--n64recomp", default="/build/work/N64Recomp")
    ap.add_argument("--jobs", type=int, default=0)
    ap.add_argument("--clean", action="store_true")
    ap.add_argument("--skip-pkg", action="store_true")
    ap.add_argument("--byog", action="store_true", help="Exclude USRDIR/roms from PKG (clean public Bring-Your-Own-Game release)")
    a = ap.parse_args()

    ps3dev = os.environ.get("PS3DEV", "/usr/local/ps3dev")
    psl1ght = os.environ.get("PSL1GHT", ps3dev)
    cxx = os.path.join(ps3dev, "ppu", "bin", "ppu-g++")
    strip = os.path.join(ps3dev, "ppu", "bin", "ppu-strip")
    sprxlinker = os.path.join(ps3dev, "bin", "sprxlinker")
    make_self = os.path.join(ps3dev, "bin", "make_self_npdrm")
    make_self_plain = os.path.join(ps3dev, "bin", "make_self")
    sfo = os.path.join(ps3dev, "bin", "sfo")
    pkg_py = os.path.join(ps3dev, "bin", "pkg.py")

    fork = os.path.abspath(a.fork)
    n64 = os.path.abspath(a.n64recomp)
    rt = os.path.join(fork, "recomp", "runtime")
    gen = os.path.join(fork, "recomp", "generated")
    tools = os.path.join(fork, "tools")
    build = os.path.join(fork, "build")
    hdr = os.path.join(build, "ps3_gen")
    odir = os.path.join(build, "ps3_obj")
    pkg_dir = os.path.join(build, "ps3_pkg")
    usrdir = os.path.join(pkg_dir, "USRDIR")

    if a.clean and os.path.isdir(odir):
        shutil.rmtree(odir)
    os.makedirs(hdr, exist_ok=True)
    os.makedirs(odir, exist_ok=True)
    os.makedirs(usrdir, exist_ok=True)

    if not os.path.isfile(os.path.join(gen, "funcs.h")):
        sys.exit("ERROR: missing recomp/generated/funcs.h (run translate_sams64_2.py first)")

    print("1/5 Generating PS3 recomp.h and func_table.cpp")
    hp = os.path.join(hdr, "recomp.h")
    ftp = os.path.join(hdr, "func_table.cpp")
    if not os.path.isfile(hp) or a.clean:
        run([sys.executable, os.path.join(tools, "make_recomp_header.py"),
             os.path.join(n64, "include", "recomp.h"),
             os.path.join(rt, "recomp_mem_section.txt"), hp])
    if not os.path.isfile(ftp) or a.clean:
        run([sys.executable, os.path.join(tools, "make_func_table.py"),
             os.path.join(fork, "recomp", "sams64_2.syms.toml"), ftp])

    # Patch DMULT uint64_t* overload, Big-Endian fpr union, and PowerPC FPSCR rounding mode helpers
    h = open(hp, encoding="utf-8").read()
    marker = "static inline uint32_t get_cop1_cs()"
    end_marker = "#define S32(val)"
    if "SAMS64_PS3_PATCHED" not in h:
        if marker not in h or end_marker not in h:
            sys.exit("ERROR: unexpected recomp.h structure (cop1 marker not found)")
        s_idx = h.index(marker)
        e_idx = h.index(end_marker)
        ppc_cop1 = """// SAMS64_PS3_PATCHED SAMS64_DMULT_OVERLOAD
static inline void DMULT(int64_t a, int64_t b, uint64_t* lo64, uint64_t* hi64) {
    int64_t l, h;
    DMULT(a, b, &l, &h);
    *lo64 = (uint64_t)l;
    *hi64 = (uint64_t)h;
}

static inline uint32_t get_cop1_cs() {
#if defined(__powerpc__) || defined(__powerpc64__) || defined(__lv2ppu__)
    double fpscr;
    __asm__ __volatile__("mffs %0" : "=f"(fpscr));
    uint64_t bits = 0;
    __builtin_memcpy(&bits, &fpscr, sizeof(bits));
    return (uint32_t)(bits & 0x3u); // PowerPC FPSCR RN[0:1] matches MIPS RM[1:0]
#else
    return 0;
#endif
}

static inline void set_cop1_cs(uint32_t val) {
#if defined(__powerpc__) || defined(__powerpc64__) || defined(__lv2ppu__)
    switch (val & 0x3u) {
        case 0: __asm__ __volatile__("mtfsfi 7, 0"); break;
        case 1: __asm__ __volatile__("mtfsfi 7, 1"); break;
        case 2: __asm__ __volatile__("mtfsfi 7, 2"); break;
        case 3: __asm__ __volatile__("mtfsfi 7, 3"); break;
    }
#else
    (void)val;
#endif
}

"""
        h = h[:s_idx] + ppc_cop1 + h[e_idx:]

        old_fpr = """typedef union {
    double d;
    struct {
        float fl;
        float fh;
    };
    struct {
        uint32_t u32l;
        uint32_t u32h;
    };
    uint64_t u64;
} fpr;"""
        new_fpr = """typedef union {
    double d;
#if defined(__BYTE_ORDER__) && __BYTE_ORDER__ == __ORDER_BIG_ENDIAN__
    struct {
        float fh;
        float fl;
    };
    struct {
        uint32_t u32h;
        uint32_t u32l;
    };
#else
    struct {
        float fl;
        float fh;
    };
    struct {
        uint32_t u32l;
        uint32_t u32h;
    };
#endif
    uint64_t u64;
} fpr;"""
        if old_fpr not in h:
            sys.exit("ERROR: unexpected recomp.h structure (fpr union not found)")
        h = h.replace(old_fpr, new_fpr, 1)

        # Avoid newlib missing fenv.h declarations on PowerPC PS3
        h = h.replace("#include <fenv.h>", "#ifndef __lv2ppu__\n#include <fenv.h>\n#endif", 1)

        open(hp, "w", encoding="utf-8", newline="\n").write(h)

    tasks = [(os.path.join(gen, f), "gen_" + f, "-O2") for f in sorted(os.listdir(gen))
             if f.startswith("funcs_") and f.endswith(".c")]
    tasks.append((os.path.join(hdr, "func_table.cpp"), "func_table.cpp", "-O2"))
    HOT_O3 = {"video.cpp", "video3d.cpp", "sound.cpp", "l7a1045.cpp", "io_board.cpp"}
    for f in sorted(os.listdir(rt)):
        if f.endswith(".cpp") and f not in EXCLUDE_RT_FILES:
            opt = "-O3" if f in HOT_O3 else "-O2"
            tasks.append((os.path.join(rt, f), "rt_" + f, opt))
    for sub in SUBDIRS:
        d = os.path.join(rt, sub)
        if os.path.isdir(d):
            tag = sub.replace("/", "_")
            for f in sorted(os.listdir(d)):
                if f.endswith(".cpp"):
                    opt = "-O3" if sub in ("iomcu", "audiocpu") or f in ("ps3_rsx.cpp", "ps3_rom_cache.cpp") else "-O2"
                    tasks.append((os.path.join(d, f), f"{tag}_{f}", opt))

    tasks.sort(key=lambda t: -os.path.getsize(t[0]))
    jobs = a.jobs or max(1, min(os.cpu_count() or 2, 8))

    common_flags = [
        "-x", "c++", "-std=gnu++20", "-mcpu=cell", "-mtune=cell",
        "-fno-exceptions", "-fno-rtti",
        "-D__PS3__", "-D__lv2ppu__", "-DPS3_DEBUG_LOG",
        "-D_GLIBCXX_USE_C99_STDIO=1", "-D_GNU_SOURCE",
        "-w",
        "-I", rt, "-I", hdr, "-I", gen,
        "-I", os.path.join(psl1ght, "ppu", "include"),
        "-I", os.path.join(ps3dev, "portlibs", "ppu", "include"),
    ]

    # Collect header mtime across runtime/gen/ps3_gen/platform
    def newest_header():
        best = 0.0
        for root, _, files in os.walk(rt):
            for fn in files:
                if fn.endswith((".h", ".hxx")):
                    best = max(best, os.path.getmtime(os.path.join(root, fn)))
        for d in (hdr, gen):
            for fn in os.listdir(d):
                if fn.endswith(".h"):
                    best = max(best, os.path.getmtime(os.path.join(d, fn)))
        return best

    nh = newest_header()

    def compile_one(t):
        src, name, opt = t
        obj = os.path.join(odir, name + ".o")
        dep = os.path.join(odir, name + ".d")
        if os.path.exists(obj) and os.path.getmtime(obj) > max(os.path.getmtime(src), nh):
            return src, obj, 0, ""
        cmd = [cxx] + common_flags + [opt, "-MMD", "-MP", "-MF", dep, "-c", src, "-o", obj]
        p = subprocess.run(cmd, stdout=subprocess.PIPE, stderr=subprocess.STDOUT, text=True, errors="replace")
        return src, obj, p.returncode, p.stdout

    print(f"2/5 Compiling {len(tasks)} translation units ({jobs} parallel jobs)")
    objs, bad, done = [], [], 0
    with concurrent.futures.ThreadPoolExecutor(max_workers=jobs) as ex:
        for f in concurrent.futures.as_completed([ex.submit(compile_one, t) for t in tasks]):
            src, obj, rc, out = f.result()
            done += 1
            if rc:
                bad.append(src)
                print(f"\n--- FAIL {os.path.basename(src)} ---\n{out[:3000]}", flush=True)
            else:
                objs.append(obj)
            print(f"\r  [{done}/{len(tasks)}] ok={len(objs)} fail={len(bad)}", end="", flush=True)
    print()
    if bad:
        sys.exit(f"ERROR: {len(bad)} file(s) failed: " + ", ".join(os.path.basename(b) for b in bad))

    print("3/5 Linking PS3 ELF")
    elf = os.path.join(build, "samurecomp2.elf")
    rsp = os.path.join(build, "ps3_link.rsp")
    # Preserve deterministic link order
    objs.sort()
    open(rsp, "w").write("".join(f'"{o}"\n' for o in objs))
    ldflags = [
        "-mcpu=cell", "-mtune=cell",
        f"-B{os.path.join(psl1ght, 'ppu', 'lib')}",
        f"-L{os.path.join(psl1ght, 'ppu', 'lib')}",
        f"-L{os.path.join(ps3dev, 'portlibs', 'ppu', 'lib')}",
        f"-Wl,-Map,{os.path.join(build, 'samurecomp2.map')}",
    ]
    libs = [
        "-lrsx", "-lgcm_sys", "-laudio", "-lio", "-lsysutil", "-lsysmodule",
        "-lrt", "-llv2", "-lm", "-lstdc++", "-lgcc",
    ]
    run([cxx, "-O2"] + ldflags + ["@" + rsp, "-o", elf] + libs)
    print(f"  ELF size: {os.path.getsize(elf) / 1048576:.2f} MB")

    if a.skip_pkg:
        print("Skipping PKG (--skip-pkg)")
        return

    print("4/5 Stripping, sprxlinker, make_self_npdrm -> EBOOT.BIN & make_self -> REBOOT.SELF")
    stripped = os.path.join(build, "samurecomp2.stripped.elf")
    shutil.copy2(elf, stripped)
    run([strip, stripped])
    run([sprxlinker, stripped])
    eboot = os.path.join(usrdir, "EBOOT.BIN")
    run([make_self, stripped, eboot, CONTENT_ID])
    reboot_self = os.path.join(usrdir, "REBOOT.SELF")
    run([make_self_plain, stripped, reboot_self])
    print(f"  EBOOT.BIN size: {os.path.getsize(eboot) / 1048576:.2f} MB")
    print(f"  REBOOT.SELF size: {os.path.getsize(reboot_self) / 1048576:.2f} MB")

    print("5/5 Creating PARAM.SFO, media, and packaging .pkg")
    run([sys.executable, os.path.join(tools, "sams64_2", "make_ps3_media.py"), pkg_dir])

    # In --byog mode, stage a clean ROM-free package directory so public releases never ship copyrighted assets.
    stage_dir = pkg_dir
    out_name = "samurecomp2-ps3-byog.pkg" if a.byog else "samurecomp2-ps3.pkg"
    if a.byog:
        stage_dir = os.path.join(build, "ps3_pkg_byog")
        if os.path.isdir(stage_dir):
            shutil.rmtree(stage_dir)
        os.makedirs(os.path.join(stage_dir, "USRDIR"), exist_ok=True)
        shutil.copy2(eboot, os.path.join(stage_dir, "USRDIR", "EBOOT.BIN"))
        shutil.copy2(reboot_self, os.path.join(stage_dir, "USRDIR", "REBOOT.SELF"))
        for media in ("ICON0.PNG", "PIC1.PNG", "SND0.AT3"):
            mp = os.path.join(pkg_dir, media)
            if os.path.isfile(mp):
                shutil.copy2(mp, os.path.join(stage_dir, media))

    sfo_path = os.path.join(stage_dir, "PARAM.SFO")
    run([sfo, "--fromxml", os.path.join(ps3dev, "bin", "sfo.xml"),
         sfo_path, f"--title={TITLE}", f"--appid={TITLE_ID}"])

    out_pkg = os.path.join(build, out_name)
    if os.path.exists(out_pkg):
        os.remove(out_pkg)
    run([sys.executable, pkg_py, "--contentid", CONTENT_ID, stage_dir + "/", out_pkg], cwd=build)
    pkg_bin = os.path.join(ps3dev, "bin", "pkg")
    if os.path.isfile(pkg_bin):
        out_list = run([pkg_bin, "--list", out_pkg])
        if "USRDIR/EBOOT.BIN" not in out_list or "USRDIR/REBOOT.SELF" not in out_list:
            sys.exit("ERROR: USRDIR/EBOOT.BIN or USRDIR/REBOOT.SELF missing from generated PKG!")
        if a.byog and "USRDIR/roms" in out_list:
            sys.exit("ERROR: --byog PKG must NOT contain USRDIR/roms!")
    print(f"\nDONE! PKG ready: {out_pkg} ({os.path.getsize(out_pkg) / 1048576:.2f} MB)")


if __name__ == "__main__":
    main()
