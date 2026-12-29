// Minimal PS3 frontend implementing frontend/frontend.h without Win32/D3D11.
#include "../../frontend/frontend.h"
#include "../../hw.h"
#include "ps3_log.h"
#include "ps3_rsx.h"
#include "ps3_input.h"
#ifdef __lv2ppu__
#include <sysutil/sysutil.h>
#endif

#include <chrono>
#include <cstdio>
#include <cstring>
#include <string>
#include <vector>

namespace {

bool g_headless = false;
std::string g_nvram_path;
std::vector<uint8_t> g_nvram_shadow;
uint32_t g_nvram_frame_cd = 0;

std::chrono::steady_clock::time_point g_last_fps_t;
uint32_t g_fps_frames = 0;
double g_cur_fps = 0.0;
double g_cur_ms = 0.0;

} // namespace

// Declared in ps3_rom_cache stats hook from video.cpp / hw.cpp
extern "C" void ps3_get_cache_stats(uint64_t* sc_h, uint64_t* sc_m,
                                    uint64_t* sp_h, uint64_t* sp_m,
                                    uint64_t* cr_h, uint64_t* cr_m);

void fe_init(const FeOptions& opt) {
    g_headless = opt.headless;
    g_last_fps_t = std::chrono::steady_clock::now();
    PS3_LOGI("fe", "PS3 frontend initialized (headless=%d)", (int)g_headless);
}

int fe_override_setting(const char*) { return 0; }
const char* fe_bios_file(void) { return "bios_us.bin"; }
void fe_note_running_bios(const char* file) {
    PS3_LOGI("boot", "active BIOS: %s", file ? file : "brom1.bin");
}

void fe_window_open(void) {
    if (!g_headless) {
        ps3_rsx_init();
        ps3_input_init();
    }
}

extern "C" void ps3_fe_tick_overlay(void) {
    if (g_headless) return;
#ifdef __lv2ppu__
    sysUtilCheckCallback();
#endif
    auto now = std::chrono::steady_clock::now();
    g_fps_frames++;
    double elapsed = std::chrono::duration<double>(now - g_last_fps_t).count();
    if (elapsed >= 0.5) {
        g_cur_fps = (double)g_fps_frames / elapsed;
        g_cur_ms = (elapsed * 1000.0) / (double)g_fps_frames;
        g_fps_frames = 0;
        g_last_fps_t = now;
    }

    uint64_t sc_h = 0, sc_m = 0, sp_h = 0, sp_m = 0, cr_h = 0, cr_m = 0;
    ps3_get_cache_stats(&sc_h, &sc_m, &sp_h, &sp_m, &cr_h, &cr_m);
    ps3_rsx_set_overlay_stats(g_cur_fps, g_cur_ms, hw_frame_number(), g_ticks,
                              sc_h, sc_m, sp_h, sp_m, cr_h, cr_m);
}

void fe_present_frame(const uint32_t* rgb, int w, int h) {
    if (g_headless) return;
    ps3_fe_tick_overlay();
    ps3_rsx_present(rgb, w, h);
}

bool fe_window_active(void) { return !g_headless && ps3_rsx_is_ready(); }

void fe_read_host(bool p[2][10], bool* service, bool* test) {
    ps3_input_read(p, service, test);
}

void fe_controls_load(void) {}
uint64_t fe_activity(void) { return 0; }
void fe_wait_pump(void) {}

int fe_dialog_frame(const char*, const char*, const char*, const char*) { return 0; }
void fe_dialog_off(void) {}
void fe_stall_frame(const char*) {}
void fe_stall_end(void) {}
void fe_toast(const char* text) { if (text) PS3_LOGI("toast", "%s", text); }
[[noreturn]] void fe_relaunch(const char*) { hw_fatal("fe_relaunch unsupported on PS3"); }

void fe_nvram_init(const char* path) {
    if (!path || !*path) return;
    g_nvram_path = path;
    uint32_t* nv = hw_phys_words(0x1F800000);
    if (!nv) return;
    FILE* f = fopen(g_nvram_path.c_str(), "rb");
    if (f) {
        fread(nv, 1, 0x4000, f);
        fclose(f);
        PS3_LOGI("nvram", "loaded %s", g_nvram_path.c_str());
    } else {
        PS3_LOGI("nvram", "no existing nvram at %s (starting fresh)", g_nvram_path.c_str());
    }
    g_nvram_shadow.assign((uint8_t*)nv, (uint8_t*)nv + 0x4000);
}

void fe_nvram_save(void) {
    if (g_nvram_path.empty()) return;
    uint32_t* nv = hw_phys_words(0x1F800000);
    if (!nv) return;
    FILE* f = fopen(g_nvram_path.c_str(), "wb");
    if (!f) {
        PS3_LOGW("nvram", "failed to write %s", g_nvram_path.c_str());
        return;
    }
    fwrite(nv, 1, 0x4000, f);
    fclose(f);
    g_nvram_shadow.assign((uint8_t*)nv, (uint8_t*)nv + 0x4000);
}

void fe_nvram_tick(void) {
    if (g_nvram_path.empty()) return;
    // Check every ~60s during gameplay to avoid /dev_hdd0 SATA stall spikes on PPU 0;
    // NVRAM is always saved synchronously on Service Menu reboot, clean exit, and fatal error.
    if (++g_nvram_frame_cd < 3600) return;
    g_nvram_frame_cd = 0;
    uint32_t* nv = hw_phys_words(0x1F800000);
    if (nv && memcmp(nv, g_nvram_shadow.data(), 0x4000) != 0) {
        fe_nvram_save();
    }
}

const char* fe_nvram_path(void) { return g_nvram_path.empty() ? nullptr : g_nvram_path.c_str(); }
const char* fe_default_nvram_path(void) { return "/dev_hdd0/game/SAMS642WR/USRDIR/nvram.bin"; }
void fe_note_log_file(bool) {}
int fe_volume(void) { return 100; }

// Extra frontend hook called by video.cpp
bool fe_setting_enhanced(void) { return false; }
