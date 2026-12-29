// PS3 entry point for SamuRecomp 2 (Samurai Shodown 64: Warriors Rage).
#include "../../hw.h"
#include "../../video.h"
#include "../../input.h"
#include "funcs.h"
#include "../../frontend/frontend.h"
#include "ps3_log.h"
#include "ps3_rsx.h"
#include "ps3_audio.h"
#include "ps3_input.h"
#include "ps3_async.h"
#include "ps3_spu_io.h"
#include "ps3_spu_v53.h"
#include "ps3_spu_dsp.h"
#include "ps3_spu_v3d.h"

#include <csetjmp>
#include <cstdio>
#include <cstdlib>
#include <cstring>
#include <string>

#ifdef __lv2ppu__
#include <sysutil/sysutil.h>
#include <sys/process.h>
#include <lv2/process.h>
SYS_PROCESS_PARAM(1001, 0x100000); // priority 1001, 1 MB main PPU stack for deep recompiled call stacks
#endif

static recomp_context g_ctx;
volatile bool g_ps3_quit_requested = false;
static jmp_buf g_ps3_reset_jmp;
static volatile bool g_ps3_reset_armed = false;
static char g_ps3_self_path[256] = "/dev_hdd0/game/SAMS642WR/USRDIR/EBOOT.BIN";
static bool file_exists(const std::string& p);

extern "C" {
bool ps3_byog_assets_ready(const char* rom_dir);
bool ps3_byog_run_installer(const char* out_dir);
}

extern "C" void ps3_clean_shutdown_and_exit(bool reboot, uint32_t frame) {
    PS3_LOGI("exit", "1/9 clean %s start at frame %u", reboot ? "reboot" : "exit", frame); ps3_log_flush();
    ps3_async_shutdown();
    PS3_LOGI("exit", "2/9 async done"); ps3_log_flush();
    ps3_spu_v3d_shutdown();
    PS3_LOGI("exit", "3/9 spu_v3d done"); ps3_log_flush();
    ps3_spu_v53_shutdown();
    PS3_LOGI("exit", "4/9 spu_v53 done"); ps3_log_flush();
    ps3_spu_dsp_shutdown();
    PS3_LOGI("exit", "5/9 spu_dsp done"); ps3_log_flush();
    ps3_spu_io_shutdown();
    PS3_LOGI("exit", "6/9 spu_io done"); ps3_log_flush();
    fe_nvram_save();
    PS3_LOGI("exit", "7/9 nvram saved"); ps3_log_flush();
    ps3_audio_close();
    PS3_LOGI("exit", "8/9 audio closed"); ps3_log_flush();
    ps3_input_shutdown();
    ps3_rsx_shutdown();
#ifdef __lv2ppu__
    if (reboot) {
        static const char* kRebootSelf = "/dev_hdd0/game/SAMS642WR/USRDIR/REBOOT.SELF";
        const char* spawn_path = file_exists(kRebootSelf) ? kRebootSelf
            : (g_ps3_self_path[0] ? g_ps3_self_path : "/dev_hdd0/game/SAMS642WR/USRDIR/EBOOT.BIN");
        PS3_LOGI("exit", "9/9 input+rsx closed -> sysProcessExitSpawn2(%s)", spawn_path); ps3_log_flush();
        sysProcessExitSpawn2(spawn_path, nullptr, nullptr, nullptr, 0, 1001, SYS_PROCESS_SPAWN_STACK_SIZE_1M);
        PS3_LOGE("exit", "sysProcessExitSpawn2(%s) returned unexpectedly!", spawn_path); ps3_log_flush();
        ps3_log_shutdown();
        sysUtilUnregisterCallback(0);
        sysProcessExit(0);
    }
    PS3_LOGI("exit", "9/9 input+rsx closed -> sysProcessExit(0)"); ps3_log_flush();
    ps3_log_shutdown();
    sysUtilUnregisterCallback(0);
    sysProcessExit(0);
#else
    ps3_log_shutdown();
    exit(0);
#endif
}

extern "C" void ps3_mips_soft_reset(void) {
    if (g_ps3_reset_armed) {
        longjmp(g_ps3_reset_jmp, 1);
    }
    hw_fatal("MIPS reset vector 0xBFC00000 before boot loop armed");
}

extern "C" void ps3_sys_exit(void) {
#ifdef __lv2ppu__
    sysUtilUnregisterCallback(0);
    sysProcessExit(0);
#endif
    exit(0);
}

#ifdef __lv2ppu__
static void on_sysutil_event(u64 status, u64 param, void*) {
    (void)param;
    if (status == SYSUTIL_EXIT_GAME) {
        PS3_LOGI("sysutil", "EXIT_GAME requested by XMB");
        g_ps3_quit_requested = true;
    }
}
#endif

static bool file_exists(const std::string& p) {
    FILE* f = fopen(p.c_str(), "rb");
    if (!f) return false;
    fclose(f);
    return true;
}

static const char* find_rom_dir(void) {
    static const char* kCandidates[] = {
        "/dev_hdd0/game/SAMS642WR/USRDIR/roms",
        "/dev_hdd0/roms/sams64_2_pkg",
        "/dev_usb000/roms/sams64_2_pkg",
        "/dev_usb001/roms/sams64_2_pkg",
        "roms",
    };
    for (const char* d : kCandidates) {
        std::string probe = std::string(d) + "/sams64_2/cartrom.bin";
        if (file_exists(probe)) return d;
    }
    return kCandidates[0];
}

static void ps3_fatal_hook(const char* message) {
    PS3_LOGE("fatal", "%s", message ? message : "(null)");
    ps3_subsys_set(PS3_SYS_GAME, PS3_STATE_FAILED, message);
    ps3_log_flush();
    fe_nvram_save();
}

int main(int argc, char** argv) {
    if (argc > 0 && argv && argv[0] && argv[0][0] == '/' && file_exists(argv[0])) {
        strncpy(g_ps3_self_path, argv[0], sizeof(g_ps3_self_path) - 1);
        g_ps3_self_path[sizeof(g_ps3_self_path) - 1] = '\0';
    }

    ps3_log_init("/dev_hdd0/game/SAMS642WR/USRDIR/samurecomp_ps3.log");
    PS3_LOGI("boot", "=== SamuRecomp 2 PS3 (Samurai Shodown 64: Warriors Rage) ===");
    PS3_LOGI("boot", "self_path=%s", g_ps3_self_path);
    PS3_LOGI("mem", "initial user memory: avail=%u MB / total=%u MB",
             ps3_mem_avail_kb() / 1024u, ps3_mem_total_kb() / 1024u);

#ifdef __lv2ppu__
    sysUtilRegisterCallback(0, on_sysutil_event, nullptr);
#endif

    g_fatal_hook = ps3_fatal_hook;

    const char* rom_dir = find_rom_dir();
    if (!ps3_byog_assets_ready(rom_dir)) {
        PS3_LOGI("byog", "assets missing at %s -> launching on-PS3 BYOG installer", rom_dir);
        ps3_rsx_init();
        ps3_input_init();
        const char* target_dir = "/dev_hdd0/game/SAMS642WR/USRDIR/roms";
        if (!ps3_byog_run_installer(target_dir)) {
            PS3_LOGI("byog", "installer cancelled/exited by user");
            ps3_input_shutdown();
            ps3_rsx_shutdown();
            ps3_log_shutdown();
#ifdef __lv2ppu__
            sysUtilUnregisterCallback(0);
            sysProcessExit(0);
#endif
            return 0;
        }
        rom_dir = target_dir;
    }
    PS3_LOGI("rom", "selected rom_dir=%s", rom_dir);

    HwConfig cfg = {};
    cfg.rom_dir = rom_dir;
    cfg.max_frames = 0;
    cfg.ticks_per_frame = 50000;
    cfg.io_log_limit = 64;
    cfg.trace_io = 0;
    cfg.sound_play = 1;
    cfg.wav_path = nullptr;
    cfg.bios_file = "bios_us.bin";

    std::string bios_check = std::string(rom_dir) + "/hng64/bios_us.bin";
    if (!file_exists(bios_check)) {
        cfg.bios_file = "brom1.bin";
        PS3_LOGW("boot", "bios_us.bin not found, falling back to brom1.bin");
    }

    FeOptions fe = {};
    fe.headless = false;
    fe.throttle = false; // RSX vsync paces frames naturally
    fe_init(fe);
    fe_note_running_bios(cfg.bios_file);

    ps3_subsys_set(PS3_SYS_GAME, PS3_STATE_INITING, "starting hw_init");
    hw_init(&cfg);
    fe_nvram_init(fe_default_nvram_path());

    PS3_LOGI("mem", "after hw_init: avail=%u MB / total=%u MB",
             ps3_mem_avail_kb() / 1024u, ps3_mem_total_kb() / 1024u);
    ps3_log_flush();

    if (setjmp(g_ps3_reset_jmp) != 0) {
        g_ps3_reset_armed = false;
        PS3_LOGI("boot", "arcade soft-reset (0xBFC00000) -> full clean reboot via sysProcessExitSpawn2");
        ps3_log_flush();
        ps3_clean_shutdown_and_exit(true, hw_frame_number());
        return 0;
    }
    g_ps3_reset_armed = true;
    hw_boot(&g_ctx);
    ps3_subsys_set(PS3_SYS_GAME, PS3_STATE_RUNNING, "entering func_80001000");
    ps3_log_flush();

    func_80001000(g_ram, &g_ctx);
    g_ps3_reset_armed = false;

    PS3_LOGW("boot", "game entry point returned unexpectedly");
    ps3_clean_shutdown_and_exit(false, hw_frame_number());
    return 0;
}
