#include "ps3_rsx.h"
#include "ps3_log.h"
#include "ps3_spu_v3d.h"
#include "rsx_shaders.h"

#include <algorithm>
#include <chrono>
#include <cmath>
#include <cstdio>
#include <cstdlib>
#include <cstring>
#include <malloc.h>
#include <vector>

#ifdef __lv2ppu__
#include <rsx/rsx.h>
#include <rsx/gcm_sys.h>
#include <rsx/rsx_program.h>
#include <sysutil/video.h>
#include <unistd.h>
#endif

namespace {

constexpr int SRC_W = 512;
constexpr int SRC_H = 448;
constexpr int OVL_H = 48;
constexpr int MENU_W = 320;
constexpr int MENU_H = 184;
constexpr u32 GCM_LABEL_INDEX = 255;

bool g_ready = false;
bool g_vram_roms_ok = false;
bool g_overlay_on = false; // default OFF (toggle with L3 + R3)
int g_max_res_scale = 1;
int g_res_scale = 1;
int g_crt_mode = 0;        // 0=OFF, 1=SCANLINE, 2=CRT-FLAT, 3=CRT-CURVE
int g_wide_mode = 0;       // 0=4:3, 1=16:9 WIDE (auto 4:3 on non-arena menus/select/story)
float g_cur_wide_k = 1.0f; // active widescreen factor for this frame (1.0=4:3, 1.333=16:9)
bool g_last_wide_active = false;
bool g_last_3d_clipped = false;
int g_wide_hold = 0;
int g_disp_clear_cnt = 2;  // clear both display buffers once on mode change (saves 8.3 MB/f!)
bool g_menu_open = false;
int g_menu_cursor = 0;     // 0=Resolution, 1=CRT Filter, 2=Aspect Ratio, 3=Service Menu, 4=Exit Game
uint32_t g_disp_w = 1280;
uint32_t g_disp_h = 720;

struct OverlayStats {
    double fps = 0.0;
    double frame_ms = 0.0;
    uint32_t emu_frame = 0;
    uint64_t ticks = 0;
    uint64_t sc_hit = 0, sc_miss = 0;
    uint64_t sp_hit = 0, sp_miss = 0;
    uint64_t cr_hit = 0, cr_miss = 0;
} g_stats;

// 3D frame command list (collected during MIPS dl_upload, executed on RSX in ps3_rsx_render_frame)
std::vector<Ps3Rsx3dTri> g_3d_tris;
bool g_3d_clear_pending = true;
uint32_t g_last_3d_tris = 0;
uint32_t g_last_spr_quads = 0;
double g_p_submit = 0, g_p_pal = 0, g_p_tm = 0, g_p_spr = 0, g_p_d3 = 0, g_p_flip = 0;

// Compact 5x7 ASCII font for debug overlay
static const uint8_t* glyph5x7(char c) {
    if (c >= 'a' && c <= 'z') c = (char)(c - 'a' + 'A');
    static const uint8_t kBlank[5] = {0,0,0,0,0};
    switch (c) {
    case 'A': { static const uint8_t g[5]={0x7E,0x11,0x11,0x11,0x7E}; return g; }
    case 'B': { static const uint8_t g[5]={0x7F,0x49,0x49,0x49,0x36}; return g; }
    case 'C': { static const uint8_t g[5]={0x3E,0x41,0x41,0x41,0x22}; return g; }
    case 'D': { static const uint8_t g[5]={0x7F,0x41,0x41,0x22,0x1C}; return g; }
    case 'E': { static const uint8_t g[5]={0x7F,0x49,0x49,0x49,0x41}; return g; }
    case 'F': { static const uint8_t g[5]={0x7F,0x09,0x09,0x09,0x01}; return g; }
    case 'G': { static const uint8_t g[5]={0x3E,0x41,0x49,0x49,0x7A}; return g; }
    case 'H': { static const uint8_t g[5]={0x7F,0x08,0x08,0x08,0x7F}; return g; }
    case 'I': { static const uint8_t g[5]={0x00,0x41,0x7F,0x41,0x00}; return g; }
    case 'J': { static const uint8_t g[5]={0x20,0x40,0x41,0x3F,0x01}; return g; }
    case 'K': { static const uint8_t g[5]={0x7F,0x08,0x14,0x22,0x41}; return g; }
    case 'L': { static const uint8_t g[5]={0x7F,0x40,0x40,0x40,0x40}; return g; }
    case 'M': { static const uint8_t g[5]={0x7F,0x02,0x0C,0x02,0x7F}; return g; }
    case 'N': { static const uint8_t g[5]={0x7F,0x04,0x08,0x10,0x7F}; return g; }
    case 'O': { static const uint8_t g[5]={0x3E,0x41,0x41,0x41,0x3E}; return g; }
    case 'P': { static const uint8_t g[5]={0x7F,0x09,0x09,0x09,0x06}; return g; }
    case 'Q': { static const uint8_t g[5]={0x3E,0x41,0x51,0x21,0x5E}; return g; }
    case 'R': { static const uint8_t g[5]={0x7F,0x09,0x19,0x29,0x46}; return g; }
    case 'S': { static const uint8_t g[5]={0x46,0x49,0x49,0x49,0x31}; return g; }
    case 'T': { static const uint8_t g[5]={0x01,0x01,0x7F,0x01,0x01}; return g; }
    case 'U': { static const uint8_t g[5]={0x3F,0x40,0x40,0x40,0x3F}; return g; }
    case 'V': { static const uint8_t g[5]={0x1F,0x20,0x40,0x20,0x1F}; return g; }
    case 'W': { static const uint8_t g[5]={0x3F,0x40,0x38,0x40,0x3F}; return g; }
    case 'X': { static const uint8_t g[5]={0x63,0x14,0x08,0x14,0x63}; return g; }
    case 'Y': { static const uint8_t g[5]={0x07,0x08,0x70,0x08,0x07}; return g; }
    case 'Z': { static const uint8_t g[5]={0x61,0x51,0x49,0x45,0x43}; return g; }
    case '0': { static const uint8_t g[5]={0x3E,0x51,0x49,0x45,0x3E}; return g; }
    case '1': { static const uint8_t g[5]={0x00,0x42,0x7F,0x40,0x00}; return g; }
    case '2': { static const uint8_t g[5]={0x42,0x61,0x51,0x49,0x46}; return g; }
    case '3': { static const uint8_t g[5]={0x21,0x41,0x45,0x4B,0x31}; return g; }
    case '4': { static const uint8_t g[5]={0x18,0x14,0x12,0x7F,0x10}; return g; }
    case '5': { static const uint8_t g[5]={0x27,0x45,0x45,0x45,0x39}; return g; }
    case '6': { static const uint8_t g[5]={0x3C,0x4A,0x49,0x49,0x30}; return g; }
    case '7': { static const uint8_t g[5]={0x01,0x71,0x09,0x05,0x03}; return g; }
    case '8': { static const uint8_t g[5]={0x36,0x49,0x49,0x49,0x36}; return g; }
    case '9': { static const uint8_t g[5]={0x06,0x49,0x49,0x29,0x1E}; return g; }
    case ':': { static const uint8_t g[5]={0x00,0x36,0x36,0x00,0x00}; return g; }
    case '.': { static const uint8_t g[5]={0x00,0x60,0x60,0x00,0x00}; return g; }
    case ',': { static const uint8_t g[5]={0x00,0x50,0x30,0x00,0x00}; return g; }
    case '-': { static const uint8_t g[5]={0x08,0x08,0x08,0x08,0x08}; return g; }
    case '+': { static const uint8_t g[5]={0x08,0x08,0x3E,0x08,0x08}; return g; }
    case '/': { static const uint8_t g[5]={0x20,0x10,0x08,0x04,0x02}; return g; }
    case '%': { static const uint8_t g[5]={0x23,0x13,0x08,0x64,0x62}; return g; }
    case '=': { static const uint8_t g[5]={0x14,0x14,0x14,0x14,0x14}; return g; }
    case '|': { static const uint8_t g[5]={0x00,0x00,0x7F,0x00,0x00}; return g; }
    case '[': { static const uint8_t g[5]={0x00,0x7F,0x41,0x41,0x00}; return g; }
    case ']': { static const uint8_t g[5]={0x00,0x41,0x41,0x7F,0x00}; return g; }
    case '(': { static const uint8_t g[5]={0x00,0x1C,0x22,0x41,0x00}; return g; }
    case ')': { static const uint8_t g[5]={0x00,0x41,0x22,0x1C,0x00}; return g; }
    case '<': { static const uint8_t g[5]={0x08,0x14,0x22,0x41,0x00}; return g; }
    case '>': { static const uint8_t g[5]={0x00,0x41,0x22,0x14,0x08}; return g; }
    case '!': { static const uint8_t g[5]={0x00,0x00,0x5F,0x00,0x00}; return g; }
    case '_': { static const uint8_t g[5]={0x40,0x40,0x40,0x40,0x40}; return g; }
    default:  return kBlank;
    }
}

void draw_char_buf(uint32_t* fb, int w, int h, int x, int y, char c, uint32_t color) {
    const uint8_t* g = glyph5x7(c);
    for (int col = 0; col < 5; col++) {
        uint8_t bits = g[col];
        for (int row = 0; row < 7; row++) {
            if (bits & (1u << row)) {
                int px = x + col, py = y + row;
                if (px >= 0 && px < w && py >= 0 && py < h)
                    fb[py * w + px] = color;
            }
        }
    }
}

void draw_text_buf(uint32_t* fb, int w, int h, int x, int y, const char* s, uint32_t color) {
    for (; *s; s++, x += 6) draw_char_buf(fb, w, h, x, y, *s, color);
}

void build_overlay_strip(uint32_t* dst, int w, int h) {
    // Semi-transparent dark banner (alpha 0xB8 = ~72% opacity)
    for (int i = 0; i < w * h; i++) dst[i] = 0xB8080A10u;

    char line[128];
    uint32_t avail_mb = ps3_mem_avail_kb() / 1024u;
    uint32_t total_mb = ps3_mem_total_kb() / 1024u;
    uint32_t used_mb = (total_mb >= avail_mb) ? (total_mb - avail_mb) : 0;

    snprintf(line, sizeof(line), "SAMURECOMP2 RSX | FPS:%5.1f (%4.1fMS) | F:%u | %ux%u",
             g_stats.fps, g_stats.frame_ms, g_stats.emu_frame, g_disp_w, g_disp_h);
    draw_text_buf(dst, w, h, 8, 5, line, 0xFF00FF80u);

    snprintf(line, sizeof(line), "RAM:%u/%uMB | 3DTRI:%u SPR:%u | 2D:%s 3D:%s AUD:%s IO:%s PAD:%s",
             used_mb, total_mb, g_last_3d_tris, g_last_spr_quads,
             ps3_state_short_name(ps3_subsys_get(PS3_SYS_VIDEO2D)),
             ps3_state_short_name(ps3_subsys_get(PS3_SYS_VIDEO3D)),
             ps3_state_short_name(ps3_subsys_get(PS3_SYS_AUDIO)),
             ps3_state_short_name(ps3_subsys_get(PS3_SYS_IOMCU)),
             ps3_state_short_name(ps3_subsys_get(PS3_SYS_INPUT)));
    draw_text_buf(dst, w, h, 8, 15, line, 0xFFFFFFFFu);

    snprintf(line, sizeof(line), "E:%u W:%u | %s",
             ps3_log_error_count(), ps3_log_warning_count(), ps3_log_last_alert());
    draw_text_buf(dst, w, h, 8, 25, line, ps3_log_error_count() ? 0xFFFF4040u : 0xFFFFD060u);

    draw_text_buf(dst, w, h, 8, 35, "RSX GPU 2D+3D | SEL+STA:MENU | L3+R3:OVERLAY", 0xFFAAAAAAu);
}

void draw_rect_buf(uint32_t* fb, int w, int h, int x0, int y0, int x1, int y1, uint32_t color) {
    if (x0 < 0) x0 = 0; if (y0 < 0) y0 = 0;
    if (x1 > w) x1 = w; if (y1 > h) y1 = h;
    for (int y = y0; y < y1; y++) {
        uint32_t* row = fb + y * w;
        for (int x = x0; x < x1; x++) row[x] = color;
    }
}

void build_quick_menu_buf(uint32_t* dst, int w, int h) {
    // Solid dark slate panel with crisp gold border
    draw_rect_buf(dst, w, h, 0, 0, w, h, 0xFFE0B040u);
    draw_rect_buf(dst, w, h, 2, 2, w - 2, h - 2, 0xFF101622u);
    // Title bar
    draw_rect_buf(dst, w, h, 2, 2, w - 2, 24, 0xFF1F2D48u);
    draw_text_buf(dst, w, h, 16, 9, "QUICK MENU - SAMURECOMP 2", 0xFFFFD866u);
    draw_rect_buf(dst, w, h, 2, 24, w - 2, 25, 0xFFE0B040u);

    // Entry 0: Game Resolution (1x / 2x; locked to 1x while CRT filter is active)
    const int y_row0 = 36;
    if (g_menu_cursor == 0) draw_rect_buf(dst, w, h, 10, y_row0 - 4, w - 10, y_row0 + 13, 0xFF284878u);
    char line[64];
    const char* res_txt = (g_crt_mode > 0) ? "1X (CRT LOCK)"
                        : (g_res_scale == 2) ? "2X (1024X896)" : "1X (512X448)";
    snprintf(line, sizeof(line), "%c RESOLUTION : < %s >", (g_menu_cursor == 0) ? '>' : ' ', res_txt);
    const uint32_t res_col = (g_crt_mode > 0)
        ? ((g_menu_cursor == 0) ? 0xFFFFCC66u : 0xFF9098A8u)
        : ((g_menu_cursor == 0) ? 0xFF66FFAAu : 0xFFE0E0E0u);
    draw_text_buf(dst, w, h, 18, y_row0, line, res_col);

    // Entry 1: CRT Filter (OFF / SCANLINE / CRT-FLAT / CRT-CURVE)
    const int y_row1 = 60;
    if (g_menu_cursor == 1) draw_rect_buf(dst, w, h, 10, y_row1 - 4, w - 10, y_row1 + 13, 0xFF284878u);
    static const char* const kCrtNames[4] = { "OFF", "SCANLINE", "CRT-FLAT", "CRT-CURVE" };
    snprintf(line, sizeof(line), "%c CRT FILTER : < %s >", (g_menu_cursor == 1) ? '>' : ' ', kCrtNames[g_crt_mode & 3]);
    draw_text_buf(dst, w, h, 18, y_row1, line, (g_menu_cursor == 1) ? 0xFF66FFAAu : 0xFFE0E0E0u);

    // Entry 2: Aspect Ratio (4:3 / 16:9 WIDE in arena fights)
    const int y_row2 = 84;
    if (g_menu_cursor == 2) draw_rect_buf(dst, w, h, 10, y_row2 - 4, w - 10, y_row2 + 13, 0xFF284878u);
    snprintf(line, sizeof(line), "%c ASPECT     : < %s >", (g_menu_cursor == 2) ? '>' : ' ',
             g_wide_mode ? "16:9 WIDE" : "4:3");
    draw_text_buf(dst, w, h, 18, y_row2, line, (g_menu_cursor == 2) ? 0xFF66FFAAu : 0xFFE0E0E0u);

    // Entry 3: Arcade Service / Test Menu (HNG64 uses NVRAM Test menu, no physical DIP switches)
    const int y_row3 = 108;
    if (g_menu_cursor == 3) draw_rect_buf(dst, w, h, 10, y_row3 - 4, w - 10, y_row3 + 13, 0xFF284878u);
    snprintf(line, sizeof(line), "%c SERVICE MENU", (g_menu_cursor == 3) ? '>' : ' ');
    draw_text_buf(dst, w, h, 18, y_row3, line, (g_menu_cursor == 3) ? 0xFF66FFAAu : 0xFFE0E0E0u);

    // Entry 4: Exit Game
    const int y_row4 = 132;
    if (g_menu_cursor == 4) draw_rect_buf(dst, w, h, 10, y_row4 - 4, w - 10, y_row4 + 13, 0xFF682828u);
    snprintf(line, sizeof(line), "%c EXIT GAME", (g_menu_cursor == 4) ? '>' : ' ');
    draw_text_buf(dst, w, h, 18, y_row4, line, (g_menu_cursor == 4) ? 0xFFFF8888u : 0xFFE0E0E0u);

    // Divider & footer hint
    draw_rect_buf(dst, w, h, 10, 156, w - 10, 157, 0xFF3A4A66u);
    draw_text_buf(dst, w, h, 18, 165, "UP/DN:SEL  L/R/X:OK  O/SEL+STA:CLOSE", 0xFFB0C0D8u);
}

#ifdef __lv2ppu__
gcmContextData* g_ctx = nullptr;
void* g_host_addr = nullptr;
u32 g_host_off = 0;
uint32_t* g_disp_buf[2] = {};
uint32_t g_disp_off[2] = {};
uint32_t* g_disp_depth = nullptr; u32 g_disp_depth_off = 0;
uint32_t g_disp_pitch = 0;
uint32_t g_cur_fb = 0;
bool g_first_fb = true;
u32 g_label_val = 1;

// Render targets in RSX local VRAM (allocated once up to max scale for instant zero-stall switching)
uint32_t* g_rt_color = nullptr;   u32 g_rt_color_off = 0;
uint32_t* g_rt_depth = nullptr;   u32 g_rt_depth_off = 0;
uint32_t* g_rt3d_color = nullptr; u32 g_rt3d_color_off = 0;
uint32_t* g_rt3d_depth = nullptr; u32 g_rt3d_depth_off = 0;
// 1x (512x448) offscreen targets for hybrid 2D-at-1x + 3D-at-Nx rendering (v37: 3-4x faster 2x/3x!)
uint32_t* g_rt1x_back = nullptr;  u32 g_rt1x_back_off = 0;
uint32_t* g_rt1x_front = nullptr; u32 g_rt1x_front_off = 0;
uint32_t* g_rt1x_depth = nullptr; u32 g_rt1x_depth_off = 0;
uint32_t* g_menu_vram = nullptr;  u32 g_menu_off = 0;
uint32_t* g_menu_cpu = nullptr;
bool g_last_rt_valid = false;
int g_last_rendered_sc = 1;

// Fallback CPU staging buffers
uint32_t* g_stage_buf = nullptr;
uint32_t* g_src_buf = nullptr;    u32 g_src_off = 0;

// Graphics ROM atlases in RSX 256 MB GDDR3 VRAM (frees 48 MB XDR RAM!)
uint8_t* g_scrtile_vram = nullptr; u32 g_scrtile_off = 0;
uint8_t* g_sprtile_vram = nullptr; u32 g_sprtile_off = 0;
uint8_t* g_texrom_vram  = nullptr; u32 g_texrom_off  = 0;

// Dynamic 2D/3D lookup textures in RSX VRAM
uint32_t* g_pal2d_vram = nullptr;  u32 g_pal2d_off = 0;
uint32_t* g_pal3d_vram = nullptr;  u32 g_pal3d_off = 0;
uint32_t* g_tm_vram[4] = {};       u32 g_tm_off[4] = {};
uint32_t* g_roz_vram[4] = {};      u32 g_roz_off[4] = {};
uint32_t* g_ovl_vram = nullptr;    u32 g_ovl_off = 0;
uint32_t* g_ovl_cpu = nullptr;

// Vertex ring in XDR-mapped host memory (zero-copy CPU->RSX!)
constexpr u32 VTX_RING_BYTES = 6 * 1024 * 1024;
uint8_t* g_vtx_ring = nullptr;
u32 g_vtx_ring_off = 0;
u32 g_vtx_pos = 0;

// Compiled NV40 shader programs + ucode VRAM copies
struct ShaderPair {
    const rsxVertexProgram* vp = nullptr;
    void* vp_ucode = nullptr;
    u32 vp_size = 0;
    const rsxFragmentProgram* fp = nullptr;
    void* fp_ucode_vram = nullptr;
    u32 fp_off = 0;
    u32 fp_size = 0;
};
ShaderPair g_sh_3d, g_sh_tile, g_sh_sprite, g_sh_blit;
ShaderPair g_sh_3d_spec[5];  // 0=flat, 1=8bpp, 2=4bpp, 3=8bpp_sub, 4=4bpp_sub
ShaderPair g_sh_spr_spec[2]; // 0=8bpp, 1=4bpp
rsxProgramConst* g_spr_spec_alpha[2] = {};
bool g_3d_spec_ok = false;
bool g_spr_spec_ok = false;
ShaderPair g_sh_post[3]; // 0=SCANLINE, 1=CRT-FLAT, 2=CRT-CURVE
bool g_crt_sh_ok = false;

static inline u32 rt_pitch_for_scale(int sc) {
    const u32 w = (u32)(SRC_W * sc);
    // Avoid exact 4096 B (2^12) pitch stride at 2x to prevent NV40 L1/L2 cache-set thrashing in CRT linear reads.
    return (sc == 2) ? (w * 4u + 64u) : (w * 4u);
}

// Specialized tilemap FP variants: [fast_roz 0..1][big16 0..1][bpp8 0..1]
struct TileSpec {
    const rsxFragmentProgram* fp = nullptr;
    void* ucode_src = nullptr;
    u32 size = 0;
    rsxProgramConst* u0 = nullptr;
    rsxProgramConst* u1 = nullptr;
    rsxProgramConst* u2 = nullptr;
    rsxProgramConst* u3 = nullptr;
    rsxProgramConst* u4 = nullptr;
};
TileSpec g_tm_spec[8];
u32 g_tm_max_fp_size = 0;
int g_tm_slot_var[4] = {-1, -1, -1, -1};

// Per-layer FP ucode slots in VRAM so RSX never sees overwritten constants mid-frame
void* g_tm_fp_slot[4] = {};
u32   g_tm_fp_off[4]  = {};

// Cached FP param pointers
rsxProgramConst* g_tm_u0 = nullptr;
rsxProgramConst* g_tm_u1 = nullptr;
rsxProgramConst* g_tm_u2 = nullptr;
rsxProgramConst* g_tm_u3 = nullptr;
rsxProgramConst* g_spr_alpha = nullptr;

// Shadow tracking to skip redundant VRAM uploads
uint32_t g_tm_hash[4] = {};
uint32_t g_tm_remap_key[4] = {};
bool g_tm_valid[4] = {};
bool g_pal_uploaded = false;

u32 g_dbg_frame = 0;

bool wait_flip() {
    u32 spins = 0;
    while (gcmGetFlipStatus() != 0) {
        usleep(100);
        if (++spins == 20000) { // ~2s timeout
            PS3_LOGE("rsx", "wait_flip TIMEOUT f=%u cur_fb=%u label=%u!", g_dbg_frame, g_cur_fb,
                     *(vu32*)gcmGetLabelAddress(GCM_LABEL_INDEX));
            ps3_log_flush();
            return false;
        }
    }
    gcmResetFlipStatus();
    return true;
}

void flip_fb(uint32_t idx) {
    if (gcmSetFlip(g_ctx, (u8)idx) != 0) return;
    rsxFlushBuffer(g_ctx);
    gcmSetWaitFlip(g_ctx);
}

bool wait_rsx_idle_timeout(const char* tag) {
    u32 val = g_label_val++;
    rsxSetWriteBackendLabel(g_ctx, GCM_LABEL_INDEX, val);
    rsxFlushBuffer(g_ctx);
    u32 spins = 0;
    while (*(vu32*)gcmGetLabelAddress(GCM_LABEL_INDEX) != val) {
        usleep(50);
        if (++spins == 20000) { // ~1s timeout
            PS3_LOGE("rsx", "GPU HANG at [%s] f=%u want=%u got=%u", tag, g_dbg_frame, val,
                     *(vu32*)gcmGetLabelAddress(GCM_LABEL_INDEX));
            ps3_log_flush();
            return false;
        }
    }
    return true;
}

int32_t fix_12_20(float v) { return (int32_t)(v * 1048576.0f); }

u32 alloc_vtx(const void* data, u32 bytes) {
    bytes = (bytes + 15u) & ~15u;
    if (bytes > VTX_RING_BYTES || g_vtx_pos + bytes > VTX_RING_BYTES) {
        static u32 s_warn = 0;
        if (s_warn++ < 5) {
            PS3_LOGE("rsx", "vtx_ring full/overflow! need=%u pos=%u cap=%u f=%u",
                     (unsigned)bytes, (unsigned)g_vtx_pos, (unsigned)VTX_RING_BYTES, (unsigned)g_dbg_frame);
            ps3_log_flush();
        }
        return 0xFFFFFFFFu;
    }
    u32 off = g_vtx_ring_off + g_vtx_pos;
    memcpy(g_vtx_ring + g_vtx_pos, data, bytes);
    g_vtx_pos += bytes;
    return off;
}

bool load_shader(ShaderPair& s, const uint8_t* vp_bin, const uint8_t* fp_bin, const char* name) {
    s.vp = (const rsxVertexProgram*)vp_bin;
    s.fp = (const rsxFragmentProgram*)fp_bin;
    rsxVertexProgramGetUCode(s.vp, &s.vp_ucode, &s.vp_size);
    void* fp_src = nullptr;
    rsxFragmentProgramGetUCode(s.fp, &fp_src, &s.fp_size);
    s.fp_ucode_vram = rsxMemalign(64, s.fp_size);
    if (!s.fp_ucode_vram || !s.vp_ucode || !fp_src) {
        PS3_LOGE("rsx", "shader %s load failed (vp=%u fp=%u)", name, (unsigned)s.vp_size, (unsigned)s.fp_size);
        return false;
    }
    memcpy(s.fp_ucode_vram, fp_src, s.fp_size);
    rsxAddressToOffset(s.fp_ucode_vram, &s.fp_off);
    PS3_LOGI("rsx", "shader %s ready (vp=%uB fp=%uB)", name, (unsigned)s.vp_size, (unsigned)s.fp_size);
    return true;
}

void bind_tex(u8 unit, u32 offset, u16 w, u16 h, u32 pitch, u8 fmt,
              u8 wrap_s = GCM_TEXTURE_CLAMP_TO_EDGE, u8 wrap_t = GCM_TEXTURE_CLAMP_TO_EDGE,
              bool linear = false) {
    gcmTexture t;
    memset(&t, 0, sizeof(t));
    t.format = (u8)(fmt | GCM_TEXTURE_FORMAT_LIN);
    t.mipmap = 1;
    t.dimension = GCM_TEXTURE_DIMS_2D;
    t.cubemap = GCM_FALSE;
    if (fmt == GCM_TEXTURE_FORMAT_B8) {
        // Replicate single B8 channel to R/G/B/A so shader .x reads exact byte value
        t.remap = ((GCM_TEXTURE_REMAP_TYPE_REMAP << GCM_TEXTURE_REMAP_TYPE_B_SHIFT) |
                   (GCM_TEXTURE_REMAP_TYPE_REMAP << GCM_TEXTURE_REMAP_TYPE_G_SHIFT) |
                   (GCM_TEXTURE_REMAP_TYPE_REMAP << GCM_TEXTURE_REMAP_TYPE_R_SHIFT) |
                   (GCM_TEXTURE_REMAP_TYPE_REMAP << GCM_TEXTURE_REMAP_TYPE_A_SHIFT) |
                   (GCM_TEXTURE_REMAP_COLOR_B << GCM_TEXTURE_REMAP_COLOR_B_SHIFT) |
                   (GCM_TEXTURE_REMAP_COLOR_B << GCM_TEXTURE_REMAP_COLOR_G_SHIFT) |
                   (GCM_TEXTURE_REMAP_COLOR_B << GCM_TEXTURE_REMAP_COLOR_R_SHIFT) |
                   (GCM_TEXTURE_REMAP_COLOR_B << GCM_TEXTURE_REMAP_COLOR_A_SHIFT));
    } else {
        t.remap = ((GCM_TEXTURE_REMAP_TYPE_REMAP << GCM_TEXTURE_REMAP_TYPE_B_SHIFT) |
                   (GCM_TEXTURE_REMAP_TYPE_REMAP << GCM_TEXTURE_REMAP_TYPE_G_SHIFT) |
                   (GCM_TEXTURE_REMAP_TYPE_REMAP << GCM_TEXTURE_REMAP_TYPE_R_SHIFT) |
                   (GCM_TEXTURE_REMAP_TYPE_REMAP << GCM_TEXTURE_REMAP_TYPE_A_SHIFT) |
                   (GCM_TEXTURE_REMAP_COLOR_B << GCM_TEXTURE_REMAP_COLOR_B_SHIFT) |
                   (GCM_TEXTURE_REMAP_COLOR_G << GCM_TEXTURE_REMAP_COLOR_G_SHIFT) |
                   (GCM_TEXTURE_REMAP_COLOR_R << GCM_TEXTURE_REMAP_COLOR_R_SHIFT) |
                   (GCM_TEXTURE_REMAP_COLOR_A << GCM_TEXTURE_REMAP_COLOR_A_SHIFT));
    }
    t.width = w;
    t.height = h;
    t.depth = 1;
    t.location = GCM_LOCATION_RSX;
    t.pitch = pitch;
    t.offset = offset;
    rsxLoadTexture(g_ctx, unit, &t);
    rsxTextureControl(g_ctx, unit, GCM_TRUE, 0, 0, GCM_TEXTURE_ANISO_LOW);
    const u8 filt = linear ? GCM_TEXTURE_LINEAR : GCM_TEXTURE_NEAREST;
    rsxTextureFilter(g_ctx, unit, 0, filt, filt, GCM_TEXTURE_CONVOLUTION_QUINCUNX);
    rsxTextureWrapMode(g_ctx, unit, wrap_s, wrap_t, GCM_TEXTURE_CLAMP_TO_EDGE, 0, GCM_TEXTURE_ZFUNC_LESS, 0);
}

void set_rt(u32 col_off, u32 col_pitch, u32 dep_off, u32 dep_pitch, u16 w, u16 h) {
    gcmSurface sf;
    memset(&sf, 0, sizeof(sf));
    sf.colorFormat = GCM_SURFACE_A8R8G8B8;
    sf.colorTarget = GCM_SURFACE_TARGET_0;
    sf.colorLocation[0] = GCM_LOCATION_RSX;
    sf.colorOffset[0] = col_off;
    sf.colorPitch[0] = col_pitch;
    sf.colorLocation[1] = GCM_LOCATION_RSX; sf.colorPitch[1] = 64;
    sf.colorLocation[2] = GCM_LOCATION_RSX; sf.colorPitch[2] = 64;
    sf.colorLocation[3] = GCM_LOCATION_RSX; sf.colorPitch[3] = 64;
    sf.depthFormat = GCM_SURFACE_ZETA_Z24S8;
    sf.depthLocation = GCM_LOCATION_RSX;
    sf.depthOffset = dep_off;
    sf.depthPitch = dep_pitch;
    sf.type = GCM_SURFACE_TYPE_LINEAR;
    sf.antiAlias = GCM_SURFACE_CENTER_1;
    sf.width = w;
    sf.height = h;
    sf.x = 0;
    sf.y = 0;
    rsxSetSurface(g_ctx, &sf);
    f32 scale[4] = {w * 0.5f, h * -0.5f, 0.5f, 0.0f};
    f32 offs[4]  = {w * 0.5f, h * 0.5f,  0.5f, 0.0f};
    rsxSetViewport(g_ctx, 0, 0, w, h, 0.0f, 1.0f, scale, offs);
    rsxSetScissor(g_ctx, 0, 0, w, h);
    rsxSetViewportClip(g_ctx, 0, w, h);
}

void draw_fullscreen_quad(float x0, float y0, float x1, float y1, float u0, float v0, float u1, float v1) {
    struct V { float x, y, z, w, u, v; };
    V q[4] = {
        {x0, y0, 0.0f, 1.0f, u0, v0},
        {x1, y0, 0.0f, 1.0f, u1, v0},
        {x1, y1, 0.0f, 1.0f, u1, v1},
        {x0, y1, 0.0f, 1.0f, u0, v1},
    };
    u32 off = alloc_vtx(q, sizeof(q));
    if (off == 0xFFFFFFFFu) return;
    rsxBindVertexArrayAttrib(g_ctx, GCM_VERTEX_ATTRIB_POS,  0, off,      sizeof(V), 4, GCM_VERTEX_DATA_TYPE_F32, GCM_LOCATION_CELL);
    rsxBindVertexArrayAttrib(g_ctx, GCM_VERTEX_ATTRIB_TEX0, 0, off + 16, sizeof(V), 2, GCM_VERTEX_DATA_TYPE_F32, GCM_LOCATION_CELL);
    rsxDrawVertexArray(g_ctx, GCM_TYPE_QUADS, 0, 4);
}

bool stream_file_to_vram(const char* path, uint8_t* vram_dst, uint32_t expected_bytes, const char* tag) {
    FILE* f = fopen(path, "rb");
    if (!f) {
        PS3_LOGE("vram", "%s: failed to open %s", tag, path);
        return false;
    }
    constexpr size_t CHUNK = 1024 * 1024;
    std::vector<uint8_t> tmp(CHUNK);
    uint32_t total = 0;
    while (total < expected_bytes) {
        size_t want = std::min<size_t>(CHUNK, expected_bytes - total);
        size_t got = fread(tmp.data(), 1, want, f);
        if (got == 0) break;
        memcpy(vram_dst + total, tmp.data(), got);
        total += (uint32_t)got;
    }
    fclose(f);
    if (total != expected_bytes) {
        PS3_LOGW("vram", "%s: read %u / %u bytes", tag, total, expected_bytes);
        return false;
    }
    PS3_LOGI("vram", "%s: uploaded %.1f MB -> RSX GDDR3 VRAM", tag, total / 1048576.0);
    return true;
}

uint32_t quick_hash(const uint32_t* p, size_t words) {
    // Hash ALL tilemap words (never stride-skip!) so single-tile updates like the
    // Service Menu cursor, HUD digits, and blinking prompts always re-upload to RSX VRAM.
    if (((uintptr_t)p & 7u) == 0 && (words & 7u) == 0) {
        // Branchless 4-way unrolled bijective rotl+add uint64_t hash: 100% coverage of all 64 KB
        // (preserves B-13 cursor fix; avoids GF(2) (1+x^r)^64==0 fixed-point collapse!).
        const uint64_t* q = (const uint64_t*)p;
        const size_t n64 = words >> 1;
        uint64_t h0 = 0x9E3779B97F4A7C15ull, h1 = 0xBF58476D1CE4E5B9ull;
        uint64_t h2 = 0x94D049BB133111EBull, h3 = 0x2545F4914F6CDD1Dull;
        for (size_t i = 0; i < n64; i += 4) {
            h0 = ((h0 << 13) | (h0 >> 51)) + q[i + 0];
            h1 = ((h1 << 17) | (h1 >> 47)) + q[i + 1];
            h2 = ((h2 << 19) | (h2 >> 45)) + q[i + 2];
            h3 = ((h3 << 23) | (h3 >> 41)) + q[i + 3];
        }
        uint64_t h = (h0 ^ (h1 + 0x100000001b3ull)) + (h2 ^ (h3 << 7));
        h ^= h >> 30;
        h *= 0xbf58476d1ce4e5b9ull;
        h ^= h >> 27;
        return (uint32_t)(h ^ (h >> 32));
    }
    uint32_t h = 2166136261u;
    for (size_t i = 0; i < words; i++) {
        uint32_t v = p[i];
        if (v) { h ^= v + (uint32_t)i; h *= 16777619u; }
    }
    return h;
}
#endif

} // namespace

extern "C" {

bool ps3_rsx_init(void) {
#ifdef __lv2ppu__
    if (g_ready) return true;
    ps3_subsys_set(PS3_SYS_RSX, PS3_STATE_INITING, "initializing RSX 2D+3D GPU engine");

    // 1 MB command buffer + 8 MB host IO (2 MB IO + 6 MB zero-copy vertex ring)
    constexpr size_t HOST_SIZE = 8 * 1024 * 1024;
    g_host_addr = memalign(1024 * 1024, HOST_SIZE);
    if (!g_host_addr) {
        ps3_subsys_set(PS3_SYS_RSX, PS3_STATE_FAILED, "memalign 8MB host IO failed");
        return false;
    }
    rsxInit(&g_ctx, 0x100000, HOST_SIZE, g_host_addr);
    g_vtx_ring = (uint8_t*)g_host_addr + (2 * 1024 * 1024);
    s32 vrc = rsxAddressToOffset(g_vtx_ring, &g_vtx_ring_off);
    g_vtx_pos = 0;
    PS3_LOGI("rsx", "host=%p vtx_ring=%p rc=%d off=0x%X", g_host_addr, g_vtx_ring, (int)vrc, (unsigned)g_vtx_ring_off);

    videoState state;
    videoGetState(0, 0, &state);
    videoResolution res;
    videoGetResolution(state.displayMode.resolution, &res);
    g_disp_w = res.width;
    g_disp_h = res.height;

    videoConfiguration vconfig;
    memset(&vconfig, 0, sizeof(vconfig));
    vconfig.resolution = state.displayMode.resolution;
    vconfig.format = VIDEO_BUFFER_FORMAT_XRGB;
    vconfig.pitch = res.width * 4;
    videoConfigure(0, &vconfig, nullptr, 0);
    videoGetState(0, 0, &state);

    gcmSetFlipMode(GCM_FLIP_VSYNC);
    g_disp_pitch = g_disp_w * 4;
    for (int i = 0; i < 2; i++) {
        g_disp_buf[i] = (uint32_t*)rsxMemalign(64, (size_t)g_disp_pitch * g_disp_h);
        if (!g_disp_buf[i]) {
            ps3_subsys_set(PS3_SYS_RSX, PS3_STATE_FAILED, "display buffer VRAM alloc failed");
            return false;
        }
        memset(g_disp_buf[i], 0, (size_t)g_disp_pitch * g_disp_h);
        rsxAddressToOffset(g_disp_buf[i], &g_disp_off[i]);
        gcmSetDisplayBuffer((u8)i, g_disp_off[i], g_disp_pitch, g_disp_w, g_disp_h);
    }

    // Display depth buffer (matching g_disp_buf pitch/size for NV40 CRT shader pass)
    g_disp_depth = (uint32_t*)rsxMemalign(64, (size_t)g_disp_pitch * g_disp_h);
    if (g_disp_depth) rsxAddressToOffset(g_disp_depth, &g_disp_depth_off);

    // Allocate main 2D+3D + 3D + Z24S8 render targets once at highest fitting scale (2x -> 1x).
    // 3x dropped per PS3 1080p ceiling; 2x pool = 15.7 MB (frees ~20 MB GDDR3 VRAM!).
    for (int try_sc = 2; try_sc >= 1; try_sc--) {
        const size_t sz_2d = (size_t)rt_pitch_for_scale(try_sc) * (size_t)(SRC_H * try_sc);
        const size_t sz_3d = (size_t)(512 * try_sc) * 4u * (size_t)(512 * try_sc);
        g_rt_color   = (uint32_t*)rsxMemalign(64, sz_2d);
        g_rt_depth   = (uint32_t*)rsxMemalign(64, sz_2d);
        g_rt3d_color = (uint32_t*)rsxMemalign(64, sz_3d);
        g_rt3d_depth = (uint32_t*)rsxMemalign(64, sz_3d);
        if (g_rt_color && g_rt_depth && g_rt3d_color && g_rt3d_depth) {
            g_max_res_scale = try_sc;
            break;
        }
        if (g_rt_color)   { rsxFree(g_rt_color);   g_rt_color = nullptr; }
        if (g_rt_depth)   { rsxFree(g_rt_depth);   g_rt_depth = nullptr; }
        if (g_rt3d_color) { rsxFree(g_rt3d_color); g_rt3d_color = nullptr; }
        if (g_rt3d_depth) { rsxFree(g_rt3d_depth); g_rt3d_depth = nullptr; }
    }
    if (!g_rt_color || !g_rt_depth || !g_rt3d_color || !g_rt3d_depth) {
        ps3_subsys_set(PS3_SYS_RSX, PS3_STATE_FAILED, "render target VRAM alloc failed");
        return false;
    }
    g_res_scale = 1;
    rsxAddressToOffset(g_rt_color, &g_rt_color_off);
    rsxAddressToOffset(g_rt_depth, &g_rt_depth_off);
    rsxAddressToOffset(g_rt3d_color, &g_rt3d_color_off);
    rsxAddressToOffset(g_rt3d_depth, &g_rt3d_depth_off);
    PS3_LOGI("rsx", "RT pool allocated up to %dx (%dx%d / 3D %dx%d)",
             g_max_res_scale, SRC_W * g_max_res_scale, SRC_H * g_max_res_scale,
             512 * g_max_res_scale, 512 * g_max_res_scale);

    // Allocate 1x (512x448) hybrid 2D buffers (2.7 MB total) so 2x/3x only pay Nx fillrate on 3D!
    g_rt1x_back  = (uint32_t*)rsxMemalign(64, SRC_W * 4 * SRC_H);
    g_rt1x_front = (uint32_t*)rsxMemalign(64, SRC_W * 4 * SRC_H);
    g_rt1x_depth = (uint32_t*)rsxMemalign(64, SRC_W * 4 * SRC_H);
    if (g_rt1x_back && g_rt1x_front && g_rt1x_depth) {
        rsxAddressToOffset(g_rt1x_back,  &g_rt1x_back_off);
        rsxAddressToOffset(g_rt1x_front, &g_rt1x_front_off);
        rsxAddressToOffset(g_rt1x_depth, &g_rt1x_depth_off);
    } else {
        g_max_res_scale = 1;
        PS3_LOGW("rsx", "1x hybrid 2D buffers alloc failed -> capping res scale to 1x");
    }

    // Quick Menu texture buffer (320x112 ARGB, blitted sharply over display buffer)
    g_menu_vram = (uint32_t*)rsxMemalign(64, MENU_W * 4 * MENU_H);
    g_menu_cpu  = (uint32_t*)memalign(128, MENU_W * 4 * MENU_H);
    if (g_menu_vram) rsxAddressToOffset(g_menu_vram, &g_menu_off);

    // Fallback CPU staging buffers
    g_stage_buf = (uint32_t*)memalign(128, SRC_W * 4 * SRC_H);
    g_src_buf   = (uint32_t*)rsxMemalign(64, SRC_W * 4 * SRC_H);
    rsxAddressToOffset(g_src_buf, &g_src_off);

    // Lookup textures in RSX VRAM
    g_pal2d_vram = (uint32_t*)rsxMemalign(64, 4096 * 4 * 3);
    g_pal3d_vram = (uint32_t*)rsxMemalign(64, 4096 * 4 * 16);
    g_ovl_vram   = (uint32_t*)rsxMemalign(64, SRC_W * 4 * OVL_H);
    g_ovl_cpu    = (uint32_t*)memalign(128, SRC_W * 4 * OVL_H);
    rsxAddressToOffset(g_pal2d_vram, &g_pal2d_off);
    rsxAddressToOffset(g_pal3d_vram, &g_pal3d_off);
    rsxAddressToOffset(g_ovl_vram, &g_ovl_off);
    memset(g_pal2d_vram, 0, 4096 * 4 * 3);
    memset(g_pal3d_vram, 0, 4096 * 4 * 16);

    for (int i = 0; i < 4; i++) {
        g_tm_vram[i]  = (uint32_t*)rsxMemalign(64, 256 * 64 * 4);
        g_roz_vram[i] = (uint32_t*)rsxMemalign(64, 4 * 448 * 4);
        rsxAddressToOffset(g_tm_vram[i], &g_tm_off[i]);
        rsxAddressToOffset(g_roz_vram[i], &g_roz_off[i]);
        memset(g_tm_vram[i], 0, 256 * 64 * 4);
        memset(g_roz_vram[i], 0, 4 * 448 * 4);
    }

    // Load compiled NV40 shaders
    bool sh_ok = true;
    sh_ok &= load_shader(g_sh_3d,     hng64_3d_vp_bin,     hng64_3d_fp_bin,     "hng64_3d");
    sh_ok &= load_shader(g_sh_tile,   hng64_tile_vp_bin,   hng64_tile_fp_bin,   "hng64_tile");
    sh_ok &= load_shader(g_sh_sprite, hng64_sprite_vp_bin, hng64_sprite_fp_bin, "hng64_sprite");
    sh_ok &= load_shader(g_sh_blit,   hng64_blit_vp_bin,   hng64_blit_fp_bin,   "hng64_blit");
    g_crt_sh_ok = (g_disp_depth != nullptr);
    g_crt_sh_ok &= load_shader(g_sh_post[0], hng64_post_vp_bin, hng64_post_scan_fp_bin,  "hng64_post_scan");
    g_crt_sh_ok &= load_shader(g_sh_post[1], hng64_post_vp_bin, hng64_post_flat_fp_bin,  "hng64_post_flat");
    g_crt_sh_ok &= load_shader(g_sh_post[2], hng64_post_vp_bin, hng64_post_curve_fp_bin, "hng64_post_curve");

    g_3d_spec_ok = sh_ok;
    g_3d_spec_ok &= load_shader(g_sh_3d_spec[0], hng64_3d_vp_bin, hng64_3d_flat_fp_bin,  "hng64_3d_flat");
    g_3d_spec_ok &= load_shader(g_sh_3d_spec[1], hng64_3d_vp_bin, hng64_3d_8_fp_bin,     "hng64_3d_8");
    g_3d_spec_ok &= load_shader(g_sh_3d_spec[2], hng64_3d_vp_bin, hng64_3d_4_fp_bin,     "hng64_3d_4");
    g_3d_spec_ok &= load_shader(g_sh_3d_spec[3], hng64_3d_vp_bin, hng64_3d_8_sub_fp_bin, "hng64_3d_8_sub");
    g_3d_spec_ok &= load_shader(g_sh_3d_spec[4], hng64_3d_vp_bin, hng64_3d_4_sub_fp_bin, "hng64_3d_4_sub");

    g_spr_spec_ok = false; // v46b: restore verified hng64_sprite.fcg after partial 2D sprite regression
    PS3_LOGI("rsx", "specialized shaders: 3d=%d spr=%d rt2x_pitch=%u",
             g_3d_spec_ok ? 1 : 0, g_spr_spec_ok ? 1 : 0, (unsigned)rt_pitch_for_scale(2));

    if (sh_ok) {
        g_tm_u0 = rsxFragmentProgramGetConst(g_sh_tile.fp, "u0");
        g_tm_u1 = rsxFragmentProgramGetConst(g_sh_tile.fp, "u1");
        g_tm_u2 = rsxFragmentProgramGetConst(g_sh_tile.fp, "u2");
        g_tm_u3 = rsxFragmentProgramGetConst(g_sh_tile.fp, "u3");
        g_spr_alpha = rsxFragmentProgramGetConst(g_sh_sprite.fp, "uAlpha");
        const uint8_t* spec_bins[8] = {
            hng64_tile_r8_4_fp_bin,  hng64_tile_r8_8_fp_bin,
            hng64_tile_r16_4_fp_bin, hng64_tile_r16_8_fp_bin,
            hng64_tile_f8_4_fp_bin,  hng64_tile_f8_8_fp_bin,
            hng64_tile_f16_4_fp_bin, hng64_tile_f16_8_fp_bin,
        };
        g_tm_max_fp_size = g_sh_tile.fp_size;
        for (int v = 0; v < 8; v++) {
            TileSpec& ts = g_tm_spec[v];
            ts.fp = (const rsxFragmentProgram*)spec_bins[v];
            rsxFragmentProgramGetUCode(ts.fp, &ts.ucode_src, &ts.size);
            if (ts.size > g_tm_max_fp_size) g_tm_max_fp_size = ts.size;
            ts.u0 = rsxFragmentProgramGetConst(ts.fp, "u0");
            ts.u1 = rsxFragmentProgramGetConst(ts.fp, "u1");
            ts.u2 = rsxFragmentProgramGetConst(ts.fp, "u2");
            ts.u3 = rsxFragmentProgramGetConst(ts.fp, "u3");
            ts.u4 = rsxFragmentProgramGetConst(ts.fp, "u4");
        }
        for (int i = 0; i < 4; i++) {
            g_tm_fp_slot[i] = rsxMemalign(64, g_tm_max_fp_size);
            g_tm_slot_var[i] = -1;
            if (g_tm_fp_slot[i]) {
                memcpy(g_tm_fp_slot[i], g_sh_tile.fp_ucode_vram, g_sh_tile.fp_size);
                rsxAddressToOffset(g_tm_fp_slot[i], &g_tm_fp_off[i]);
            }
        }
        PS3_LOGI("rsx", "fp consts: tm(%p,%p,%p,%p) spr(%p) spec_max=%uB",
                 g_tm_u0, g_tm_u1, g_tm_u2, g_tm_u3, g_spr_alpha, (unsigned)g_tm_max_fp_size);
    }

    g_3d_tris.reserve(16384);
    gcmResetFlipStatus();
    *(vu32*)gcmGetLabelAddress(GCM_LABEL_INDEX) = 0;
    g_cur_fb = 0;
    g_first_fb = true;
    g_ready = true;
    PS3_LOGI("rsx", "rt=0x%X/0x%X rt3d=0x%X/0x%X pal=0x%X/0x%X ovl=0x%X fb=0x%X/0x%X",
             (unsigned)g_rt_color_off, (unsigned)g_rt_depth_off,
             (unsigned)g_rt3d_color_off, (unsigned)g_rt3d_depth_off,
             (unsigned)g_pal2d_off, (unsigned)g_pal3d_off, (unsigned)g_ovl_off,
             (unsigned)g_disp_off[0], (unsigned)g_disp_off[1]);
    ps3_log_flush();
    char msg[80];
    snprintf(msg, sizeof(msg), "RSX GPU ready %ux%u shaders=%d", g_disp_w, g_disp_h, sh_ok ? 1 : 0);
    ps3_subsys_set(PS3_SYS_RSX, sh_ok ? PS3_STATE_RUNNING : PS3_STATE_DEGRADED, msg);
    return true;
#else
    ps3_subsys_set(PS3_SYS_RSX, PS3_STATE_DEGRADED, "non-PS3 host stub");
    return false;
#endif
}

bool ps3_rsx_upload_vram_roms(const char* sams_dir) {
#ifdef __lv2ppu__
    if (!g_ready && !ps3_rsx_init()) return false;
    std::string d = std::string(sams_dir) + "/";

    g_scrtile_vram = (uint8_t*)rsxMemalign(64, 0x4000000);
    g_sprtile_vram = (uint8_t*)rsxMemalign(64, 0x4000000);
    g_texrom_vram  = (uint8_t*)rsxMemalign(64, 0x1000000);
    if (!g_scrtile_vram || !g_sprtile_vram || !g_texrom_vram) {
        PS3_LOGE("vram", "RSX VRAM alloc failed (need 144 MB GDDR3)");
        return false;
    }
    rsxAddressToOffset(g_scrtile_vram, &g_scrtile_off);
    rsxAddressToOffset(g_sprtile_vram, &g_sprtile_off);
    rsxAddressToOffset(g_texrom_vram,  &g_texrom_off);

    bool ok = true;
    ok &= stream_file_to_vram((d + "scrtile.bin").c_str(),    g_scrtile_vram, 0x4000000, "scrtile");
    ok &= stream_file_to_vram((d + "sprtile.bin").c_str(),    g_sprtile_vram, 0x4000000, "sprtile");
    ok &= stream_file_to_vram((d + "texturerom.bin").c_str(), g_texrom_vram,  0x1000000, "texturerom");
    g_vram_roms_ok = ok;
    PS3_LOGI("vram", "all 144 MB graphics ROMs resident in RSX GDDR3 VRAM (ok=%d)", ok ? 1 : 0);
    return ok;
#else
    (void)sams_dir;
    return false;
#endif
}

void ps3_rsx_shutdown(void) {
#ifdef __lv2ppu__
    if (g_ready && g_ctx) {
        gcmSetFlipHandler(nullptr);
        rsxFlushBuffer(g_ctx);
        wait_rsx_idle_timeout("shutdown");
    }
    g_ready = false;
#endif
}

bool ps3_rsx_is_ready(void) { return g_ready; }
void ps3_rsx_toggle_overlay(void) { g_overlay_on = !g_overlay_on; PS3_LOGI("overlay", "debug overlay=%s", g_overlay_on ? "ON" : "OFF"); }
bool ps3_rsx_overlay_enabled(void) { return g_overlay_on; }
void ps3_rsx_resolution(uint32_t* out_w, uint32_t* out_h) {
    if (out_w) *out_w = g_disp_w;
    if (out_h) *out_h = g_disp_h;
}

void ps3_rsx_set_overlay_stats(double fps, double frame_ms, uint32_t emu_frame, uint64_t ticks,
                               uint64_t sc_hit, uint64_t sc_miss,
                               uint64_t sp_hit, uint64_t sp_miss,
                               uint64_t cr_hit, uint64_t cr_miss) {
    g_stats.fps = fps; g_stats.frame_ms = frame_ms; g_stats.emu_frame = emu_frame; g_stats.ticks = ticks;
    g_stats.sc_hit = sc_hit; g_stats.sc_miss = sc_miss;
    g_stats.sp_hit = sp_hit; g_stats.sp_miss = sp_miss;
    g_stats.cr_hit = cr_hit; g_stats.cr_miss = cr_miss;
}

void ps3_rsx_3d_clear(void) {
    g_3d_tris.clear();
    g_3d_clear_pending = true;
}

void ps3_rsx_3d_push_tri(const Ps3Rsx3dTri& tri) {
    if (g_3d_tris.size() < 20000) g_3d_tris.push_back(tri);
}

Ps3Rsx3dTri* ps3_rsx_3d_alloc_tri(void) {
    if (__builtin_expect(g_3d_tris.size() >= 20000, 0)) return nullptr;
    g_3d_tris.emplace_back();
    return &g_3d_tris.back();
}

uint32_t ps3_rsx_3d_tri_count(void) { return (uint32_t)g_3d_tris.size(); }

void ps3_rsx_prof_take(double* gpu_submit_ms, double* pal_ms, double* tm_ms, double* spr_ms, double* d3_ms, uint32_t* tris, uint32_t* sprs) {
    if (gpu_submit_ms) *gpu_submit_ms = g_p_submit * 1000.0;
    if (pal_ms) *pal_ms = g_p_pal * 1000.0;
    if (tm_ms)  *tm_ms  = g_p_tm * 1000.0;
    if (spr_ms) *spr_ms = g_p_spr * 1000.0;
    if (d3_ms)  *d3_ms  = g_p_d3 * 1000.0;
    if (tris)   *tris   = g_last_3d_tris;
    if (sprs)   *sprs   = g_last_spr_quads;
    g_p_submit = g_p_pal = g_p_tm = g_p_spr = g_p_d3 = 0;
}

double ps3_rsx_flip_ms_take(void) {
    double v = g_p_flip * 1000.0;
    g_p_flip = 0;
    return v;
}

void ps3_rsx_gpu_prof_take(double* g3d, double* g2d, double* gov, double* gsc, double* gtot) {
    if (g3d) *g3d = 0; if (g2d) *g2d = 0; if (gov) *gov = 0; if (gsc) *gsc = 0; if (gtot) *gtot = 0;
}

void ps3_rsx_render_frame(
    uint32_t fill_rgb,
    bool screen_dis,
    const uint32_t* pal_main_4096,
    const uint32_t* pal_fade0_4096,
    const uint32_t* pal_fade1_4096,
    const uint32_t* pal_3d_65536,
    bool pal_dirty,
    bool enable_3d,
    uint32_t pal3d_base,
    int xscroll_3d,
    int min_x, int max_x, int min_y, int max_y,
    const uint8_t* layer_prio,
    const uint8_t* layer_enabled,
    const Ps3RsxTileLayer* layers,
    const Ps3RsxSpriteQuad* sprites,
    uint32_t sprite_count,
    bool sprite_zsort,
    bool sprite_blend_half
) {
#ifdef __lv2ppu__
    if (!g_ready || !g_vram_roms_ok) return;
    auto t_all = std::chrono::steady_clock::now();
    g_dbg_frame++;
    static bool s_seen_tm = false, s_seen_spr = false, s_seen_3d = false;
    static u32 s_max_tris_logged = 0;
    static bool s_rsx_stalled = false;
    if (s_rsx_stalled) return;
    bool has_tm = layer_enabled[0] || layer_enabled[1] || layer_enabled[2] || layer_enabled[3];
    bool has_spr = (sprite_count > 0);
    bool has_3d = !g_3d_tris.empty();
    bool new_3d_peak = has_3d && ((u32)g_3d_tris.size() > s_max_tris_logged + 64u || (s_max_tris_logged == 0));
    bool dbg = (g_dbg_frame <= 2);
    if (new_3d_peak) s_max_tris_logged = (u32)g_3d_tris.size();
    if (has_tm) s_seen_tm = true;
    if (has_spr) s_seen_spr = true;
    if (has_3d) s_seen_3d = true;
    auto step_chk = [&](const char* name) {
        if (!dbg) return true;
        PS3_LOGI("rdbg", "f=%u [%s] tris=%u spr=%u vtx=%uKB",
                 g_dbg_frame, name, (unsigned)g_3d_tris.size(), (unsigned)sprite_count, (unsigned)(g_vtx_pos / 1024u));
        ps3_log_flush();
        if (!wait_rsx_idle_timeout(name)) {
            s_rsx_stalled = true;
            return false;
        }
        return true;
    };

    if (!g_first_fb) {
        auto tf0 = std::chrono::steady_clock::now();
        if (!wait_flip()) {
            PS3_LOGE("rsx", "aborting RSX submits after wait_flip timeout (last tris=%u spr=%u vtx=%uKB)",
                     (unsigned)g_last_3d_tris, (unsigned)g_last_spr_quads, (unsigned)(g_vtx_pos / 1024u));
            ps3_log_flush();
            s_rsx_stalled = true;
            return;
        }
        g_p_flip += std::chrono::duration<double>(std::chrono::steady_clock::now() - tf0).count();
    } else {
        g_first_fb = false;
    }
    t_all = std::chrono::steady_clock::now();

    // Previous frame completed & flipped -> safe to reset zero-copy vertex ring from 0!
    g_vtx_pos = 0;

    rsxInvalidateTextureCache(g_ctx, GCM_INVALIDATE_TEXTURE);

    // 1. Upload dirty palettes to RSX VRAM (48 KB 2D + 256 KB 3D)
    {
        auto t0 = std::chrono::steady_clock::now();
        if (pal_dirty || !g_pal_uploaded) {
            memcpy(g_pal2d_vram + 0,    pal_main_4096,  4096 * 4);
            memcpy(g_pal2d_vram + 4096, pal_fade0_4096, 4096 * 4);
            memcpy(g_pal2d_vram + 8192, pal_fade1_4096, 4096 * 4);
            memcpy(g_pal3d_vram,        pal_3d_65536,   65536 * 4);
            g_pal_uploaded = true;
        }
        g_p_pal += std::chrono::duration<double>(std::chrono::steady_clock::now() - t0).count();
    }

    // 2. Render 3D scene directly on RSX GPU (g_rt3d_color + Z24S8) at active resolution scale!
    const int sc = (g_res_scale >= 1 && g_res_scale <= g_max_res_scale) ? g_res_scale : 1;
    const int rt_w = SRC_W * sc;
    const int rt_h = SRC_H * sc;
    const u32 rt_pitch = rt_pitch_for_scale(sc);
    const int rt3d_sz = 512 * sc;
    const float wide_k = g_cur_wide_k;
    const bool wide_active = (wide_k > 1.001f);
    const float inv_wide = wide_active ? (1.0f / wide_k) : 1.0f;
    bool any_3d_clipped = false;
    {
        auto t0 = std::chrono::steady_clock::now();
        const Ps3Rsx3dTri* tri_ptr = g_3d_tris.data();
        uint32_t tri_cnt = (uint32_t)g_3d_tris.size();
        if (ps3_spu_v3d_ready()) {
            tri_ptr = ps3_spu_v3d_wait(&tri_cnt);
        }
        g_last_3d_tris = tri_cnt;
        set_rt(g_rt3d_color_off, (u32)(rt3d_sz * 4), g_rt3d_depth_off, (u32)(rt3d_sz * 4), (u16)rt3d_sz, (u16)rt3d_sz);
        if (g_3d_clear_pending) {
            rsxSetClearColor(g_ctx, 0x00000000u);
            rsxSetClearDepthStencil(g_ctx, 0xFFFFFF00u);
            rsxClearSurface(g_ctx, GCM_CLEAR_R | GCM_CLEAR_G | GCM_CLEAR_B | GCM_CLEAR_A | GCM_CLEAR_Z | GCM_CLEAR_S);
            g_3d_clear_pending = false;
        }
        if (tri_cnt > 0 && tri_ptr) {
            rsxSetDepthTestEnable(g_ctx, GCM_TRUE);
            rsxSetDepthWriteEnable(g_ctx, GCM_TRUE);
            rsxSetDepthFunc(g_ctx, GCM_LESS);
            rsxSetBlendEquation(g_ctx, GCM_FUNC_ADD, GCM_FUNC_ADD);
            rsxSetBlendFunc(g_ctx, GCM_SRC_ALPHA, GCM_ONE_MINUS_SRC_ALPHA, GCM_ONE, GCM_ZERO);
            rsxLoadVertexProgram(g_ctx, g_sh_3d.vp, g_sh_3d.vp_ucode);
            if (!g_3d_spec_ok)
                rsxLoadFragmentProgramLocation(g_ctx, g_sh_3d.fp, g_sh_3d.fp_off, GCM_LOCATION_RSX);
            bind_tex(0, g_texrom_off, 1024, 4096, 1024 * 4, GCM_TEXTURE_FORMAT_A8R8G8B8);
            bind_tex(1, g_pal3d_off,  4096, 16,   4096 * 4, GCM_TEXTURE_FORMAT_A8R8G8B8);

            // Pack all 3D params into vertex attributes (TEXCOORD1..4) -> batch contiguous same-(scissor,blend,shader) tris!
            struct V3 {
                float x, y, z, w;
                float s, t, u2, v2;
                float p0[4];
                float p1[4];
                float p2[4];
                float p3[4];
                float r, g, b, a;
            };
            static_assert(sizeof(V3) == 112, "V3 stride must fit u8");

            // Zero-copy: write V3 vertices directly into g_vtx_ring (eliminates 722 KB/f batch + memcpy!)
            u32 batch_start_off = g_vtx_ring_off + g_vtx_pos;
            u32 batch_verts = 0;
            u16 cur_cx = 0, cur_cy = 0, cur_cw = 0, cur_ch = 0;
            u16 bound_cx = 0xFFFFu, bound_cy = 0xFFFFu, bound_cw = 0xFFFFu, bound_ch = 0xFFFFu;
            u8 cur_blend = 255, bound_blend = 255;
            u8 cur_d3_var = 255, bound_d3_var = 255;
            u32 bad_tris = 0, drawn_batches = 0, drawn_tris = 0;

            auto fast_inv_mask = [](int m) -> float {
                static constexpr float kPow2[12] = {
                    1.0f, 0.5f, 0.25f, 0.125f, 0.0625f, 0.03125f,
                    0.015625f, 0.0078125f, 0.00390625f, 0.001953125f, 0.0009765625f, 0.00048828125f
                };
                if (m <= 1) return 1.0f;
                if ((m & (m - 1)) == 0) {
                    int b = __builtin_ctz((unsigned)m);
                    if (b < 12) return kPow2[b];
                }
                return 1.0f / (float)m;
            };

            auto flush_3d = [&]() {
                if (batch_verts == 0) return;
                if (g_3d_spec_ok && cur_d3_var != bound_d3_var) {
                    const ShaderPair& sp = g_sh_3d_spec[cur_d3_var];
                    rsxLoadFragmentProgramLocation(g_ctx, sp.fp, sp.fp_off, GCM_LOCATION_RSX);
                    bound_d3_var = cur_d3_var;
                }
                if (cur_cx != bound_cx || cur_cy != bound_cy || cur_cw != bound_cw || cur_ch != bound_ch) {
                    int sc_x = cur_cx * sc, sc_w = cur_cw * sc;
                    if (wide_active) {
                        if (cur_cx == 0 && cur_cw == 512) {
                            sc_x = 0; sc_w = 512 * sc;
                        } else {
                            int wx0 = (int)(256.0f + ((float)cur_cx - 256.0f) * inv_wide);
                            int wx1 = (int)(256.0f + ((float)(cur_cx + cur_cw) - 256.0f) * inv_wide + 0.999f);
                            if (wx0 < 0) wx0 = 0;
                            if (wx1 > 512) wx1 = 512;
                            sc_x = wx0 * sc;
                            sc_w = std::max(1, (wx1 - wx0) * sc);
                        }
                    }
                    rsxSetScissor(g_ctx, (u16)sc_x, (u16)(cur_cy * sc), (u16)sc_w, (u16)(cur_ch * sc));
                    bound_cx = cur_cx; bound_cy = cur_cy; bound_cw = cur_cw; bound_ch = cur_ch;
                }
                if (cur_blend != bound_blend) {
                    rsxSetBlendEnable(g_ctx, cur_blend ? GCM_TRUE : GCM_FALSE);
                    bound_blend = cur_blend;
                }
                const u32 off = batch_start_off;
                rsxBindVertexArrayAttrib(g_ctx, GCM_VERTEX_ATTRIB_POS,    0, off,      sizeof(V3), 4, GCM_VERTEX_DATA_TYPE_F32, GCM_LOCATION_CELL);
                rsxBindVertexArrayAttrib(g_ctx, GCM_VERTEX_ATTRIB_TEX0,   0, off + 16, sizeof(V3), 4, GCM_VERTEX_DATA_TYPE_F32, GCM_LOCATION_CELL);
                rsxBindVertexArrayAttrib(g_ctx, GCM_VERTEX_ATTRIB_TEX1,   0, off + 32, sizeof(V3), 4, GCM_VERTEX_DATA_TYPE_F32, GCM_LOCATION_CELL);
                rsxBindVertexArrayAttrib(g_ctx, GCM_VERTEX_ATTRIB_TEX2,   0, off + 48, sizeof(V3), 4, GCM_VERTEX_DATA_TYPE_F32, GCM_LOCATION_CELL);
                rsxBindVertexArrayAttrib(g_ctx, GCM_VERTEX_ATTRIB_TEX3,   0, off + 64, sizeof(V3), 4, GCM_VERTEX_DATA_TYPE_F32, GCM_LOCATION_CELL);
                rsxBindVertexArrayAttrib(g_ctx, GCM_VERTEX_ATTRIB_TEX4,   0, off + 80, sizeof(V3), 4, GCM_VERTEX_DATA_TYPE_F32, GCM_LOCATION_CELL);
                rsxBindVertexArrayAttrib(g_ctx, GCM_VERTEX_ATTRIB_COLOR0, 0, off + 96, sizeof(V3), 4, GCM_VERTEX_DATA_TYPE_F32, GCM_LOCATION_CELL);
                for (u32 first = 0; first < batch_verts; ) {
                    u32 cnt = std::min<u32>(768u, batch_verts - first);
                    rsxDrawVertexArray(g_ctx, GCM_TYPE_TRIANGLES, first, cnt);
                    first += cnt;
                }
                drawn_batches++;
                drawn_tris += batch_verts / 3u;
                g_vtx_pos = (g_vtx_pos + 15u) & ~15u;
                batch_start_off = g_vtx_ring_off + g_vtx_pos;
                batch_verts = 0;
            };

            for (uint32_t ti = 0; ti < tri_cnt; ti++) {
                const Ps3Rsx3dTri& tri = tri_ptr[ti];
                if (tri.clip_l > 0 || tri.clip_r < 512) any_3d_clipped = true;
                int cx = tri.clip_l; if (cx < 0) cx = 0; else if (cx > 511) cx = 511;
                int cy = tri.clip_t; if (cy < 0) cy = 0; else if (cy > 511) cy = 511;
                int cw = tri.clip_r - cx + 1; if (cw > 512 - cx) cw = 512 - cx;
                int ch = tri.clip_b - cy + 1; if (ch > 512 - cy) ch = 512 - cy;
                if (cw <= 0 || ch <= 0) continue;

                const Ps3Rsx3dVert& v0 = tri.v[0];
                const Ps3Rsx3dVert& v1 = tri.v[1];
                const Ps3Rsx3dVert& v2 = tri.v[2];
                if (!(v0.w > 0.0001f && v1.w > 0.0001f && v2.w > 0.0001f) ||
                    !(fabsf(v0.x) < 16384.0f && fabsf(v1.x) < 16384.0f && fabsf(v2.x) < 16384.0f) ||
                    !(fabsf(v0.y) < 16384.0f && fabsf(v1.y) < 16384.0f && fabsf(v2.y) < 16384.0f) ||
                    !(fabsf(v0.z) < 1024.0f  && fabsf(v1.z) < 1024.0f  && fabsf(v2.z) < 1024.0f)) {
                    bad_tris++;
                    continue;
                }

                if (g_vtx_pos + 3u * sizeof(V3) > VTX_RING_BYTES) break;

                int sub = (tri.texPageSmall & 0xC000) >> 14;
                u8 d3_var = 0;
                if (!tri.flat) {
                    const u8 is_sub = (sub & 2) ? 2u : 0u;
                    const u8 is_4   = tri.tex4bpp ? 1u : 0u;
                    d3_var = (u8)(1u + is_sub + is_4);
                }

                u8 bl = tri.blend ? 1 : 0;
                if (batch_verts > 0 && (batch_verts >= 1024u * 3u ||
                    (g_3d_spec_ok && d3_var != cur_d3_var) ||
                    (u16)cx != cur_cx || (u16)cy != cur_cy || (u16)cw != cur_cw || (u16)ch != cur_ch || bl != cur_blend)) {
                    flush_3d();
                    if (g_vtx_pos + 3u * sizeof(V3) > VTX_RING_BYTES) break;
                }
                cur_cx = (u16)cx; cur_cy = (u16)cy; cur_cw = (u16)cw; cur_ch = (u16)ch; cur_blend = bl;
                cur_d3_var = d3_var;

                const float p30 = ((((tri.palOffset + tri.colorIndex) & 0x7FF) | pal3d_base) + 0.5f) * (1.0f / 4096.0f);
                const float p31 = (f32)pal3d_base;
                const float p32 = tri.blend ? 0.5f : 1.0f;

                constexpr float INV256 = 1.0f / 256.0f;
                V3* vp = (V3*)(g_vtx_ring + g_vtx_pos);
                g_vtx_pos += 3u * sizeof(V3);
                batch_verts += 3u;
                if (g_3d_spec_ok && tri.flat) {
                    for (int k = 0; k < 3; k++) {
                        const Ps3Rsx3dVert& sv = tri.v[k];
                        const float w = sv.w;
                        V3& vt = vp[k];
                        vt.x = (sv.x * INV256 - 1.0f) * inv_wide * w;
                        vt.y = (1.0f - sv.y * INV256) * w;
                        vt.z = (sv.z * 2.0f - 1.0f) * w;
                        vt.w = w;
                        vt.p3[0] = p30; vt.p3[1] = p31; vt.p3[2] = p32; vt.p3[3] = 1.0f;
                    }
                } else {
                    int ph = (tri.texPageSmall & 0x3F80) >> 7;
                    int pv = (tri.texPageSmall & 0x007F);
                    const bool use_sub = (sub & 2) != 0;
                    const float p00 = (f32)((u32)tri.texIndex * 1048576u);
                    const float inv_mx = use_sub ? fast_inv_mask(tri.tex_mask_x) : 1.0f;
                    const float inv_my = use_sub ? fast_inv_mask(tri.tex_mask_y) : 1.0f;
                    const float p02 = (f32)((tri.texscrollx & 0x3FFF) >> 5);
                    const float p03 = (f32)((tri.texscrolly & 0x3FFF) >> 5);
                    const float p10 = (f32)tri.tex_mask_x, p11 = (f32)tri.tex_mask_y;
                    const float p12 = (f32)(8 * ph), p13 = (f32)(8 * pv);
                    const float p20 = tri.flat ? 1.0f : 0.0f;
                    const float p21 = tri.tex4bpp ? 1.0f : 0.0f;
                    const float p22 = use_sub ? 1.0f : 0.0f;
                    const float p23 = (f32)tri.palOffset;
                    for (int k = 0; k < 3; k++) {
                        const Ps3Rsx3dVert& sv = tri.v[k];
                        const float w = sv.w;
                        V3& vt = vp[k];
                        vt.x = (sv.x * INV256 - 1.0f) * inv_wide * w;
                        vt.y = (1.0f - sv.y * INV256) * w;
                        vt.z = (sv.z * 2.0f - 1.0f) * w;
                        vt.w = w;
                        vt.s = sv.s; vt.t = sv.t; vt.u2 = 0.0f; vt.v2 = 0.0f;
                        vt.p0[0] = p00; vt.p0[1] = inv_mx; vt.p0[2] = p02; vt.p0[3] = p03;
                        vt.p1[0] = p10; vt.p1[1] = p11;    vt.p1[2] = p12; vt.p1[3] = p13;
                        vt.p2[0] = p20; vt.p2[1] = p21;    vt.p2[2] = p22; vt.p2[3] = p23;
                        vt.p3[0] = p30; vt.p3[1] = p31;    vt.p3[2] = p32; vt.p3[3] = inv_my;
                        vt.r = sv.light * INV256; vt.g = 0.0f; vt.b = 0.0f; vt.a = 1.0f;
                    }
                }
            }
            flush_3d();
            // Unbind extra vertex attributes before 2D passes
            rsxBindVertexArrayAttrib(g_ctx, GCM_VERTEX_ATTRIB_TEX1,   0, 0, 0, 0, GCM_VERTEX_DATA_TYPE_F32, GCM_LOCATION_RSX);
            rsxBindVertexArrayAttrib(g_ctx, GCM_VERTEX_ATTRIB_TEX2,   0, 0, 0, 0, GCM_VERTEX_DATA_TYPE_F32, GCM_LOCATION_RSX);
            rsxBindVertexArrayAttrib(g_ctx, GCM_VERTEX_ATTRIB_TEX3,   0, 0, 0, 0, GCM_VERTEX_DATA_TYPE_F32, GCM_LOCATION_RSX);
            rsxBindVertexArrayAttrib(g_ctx, GCM_VERTEX_ATTRIB_TEX4,   0, 0, 0, 0, GCM_VERTEX_DATA_TYPE_F32, GCM_LOCATION_RSX);
            rsxBindVertexArrayAttrib(g_ctx, GCM_VERTEX_ATTRIB_COLOR0, 0, 0, 0, 0, GCM_VERTEX_DATA_TYPE_F32, GCM_LOCATION_RSX);
            if (dbg) {
                PS3_LOGI("3d", "f=%u drawn=%u bad=%u batches=%u vtx=%uKB",
                         g_dbg_frame, drawn_tris, bad_tris, drawn_batches, (unsigned)(g_vtx_pos / 1024u));
                ps3_log_flush();
            }
            if (!step_chk("3d_draw")) return;
        }
        g_last_3d_clipped = any_3d_clipped;
        g_p_d3 += std::chrono::duration<double>(std::chrono::steady_clock::now() - t0).count();
    }

    // 3. Main scaled RSX render target (2D tilemaps + sprites + 3D layer in exact MAME priority order!)
    //    On hybrid sc > 1 active frames, opaque back_2d blit overwrites 100% of g_rt_color (saves 8-16 MB clear!).
    const bool hybrid_2d = (sc > 1 && g_rt1x_back && g_rt1x_front && g_rt1x_depth &&
                            !screen_dis && max_x >= min_x && max_y >= min_y);
    if (!hybrid_2d) {
        set_rt(g_rt_color_off, rt_pitch, g_rt_depth_off, rt_pitch, (u16)rt_w, (u16)rt_h);
        rsxSetClearColor(g_ctx, 0xFF000000u | (fill_rgb & 0x00FFFFFFu));
        rsxSetClearDepthStencil(g_ctx, 0xFFFFFF00u);
        rsxClearSurface(g_ctx, GCM_CLEAR_R | GCM_CLEAR_G | GCM_CLEAR_B | GCM_CLEAR_A | GCM_CLEAR_Z | GCM_CLEAR_S);
        step_chk("clear_2d");
    }

    g_last_spr_quads = sprite_count;

    if (!screen_dis && max_x >= min_x && max_y >= min_y) {
        // Upload dirty tilemap layers + per-scanline ROZ params
        {
            auto t0 = std::chrono::steady_clock::now();
            for (int tm = 0; tm < 4; tm++) {
                if (!layer_enabled[tm]) continue;
                const Ps3RsxTileLayer& L = layers[tm];
                uint32_t h = quick_hash(L.vram, 16384);
                uint32_t rkey = L.remap_on ? ((L.remap_mask ^ (L.remap_or << 1)) | 1u) : 0u;
                if (!g_tm_valid[tm] || g_tm_hash[tm] != h || g_tm_remap_key[tm] != rkey) {
                    if (L.remap_on) {
                        static uint32_t s_tm_stage[16384];
                        const uint32_t rm = L.remap_mask, ro = L.remap_or;
                        for (int idx = 0; idx < 16384; idx++) {
                            uint32_t val = L.vram[idx];
                            if ((val >> 21) & 1) {
                                uint32_t pal = val & 0xFFC00000u;
                                val = pal | (((val & rm) | ro) & 0x1FFFFFu);
                            }
                            s_tm_stage[idx] = val;
                        }
                        memcpy(g_tm_vram[tm], s_tm_stage, 16384 * 4);
                    } else {
                        memcpy(g_tm_vram[tm], L.vram, 16384 * 4);
                    }
                    g_tm_hash[tm] = h;
                    g_tm_remap_key[tm] = rkey;
                    g_tm_valid[tm] = true;
                }
                memcpy(g_roz_vram[tm], L.roz, 4 * 448 * 4);
            }
            g_p_tm += std::chrono::duration<double>(std::chrono::steady_clock::now() - t0).count();
        }

        // Pre-upload all sprite quad vertices preserving exact blend runs per priority band
        struct SV { float x, y, z, w, u, v, code, cbase, flags, pad; };
        struct SprRun { u32 first, count; u8 blend, is4bpp; };
        static std::vector<SV> band[8];
        static std::vector<SprRun> spr_runs[8];
        u32 spr_vtx_off[8] = {};
        for (int p = 0; p < 8; p++) { band[p].clear(); spr_runs[p].clear(); }
        if (sprite_count > 0 && sprites) {
            auto t0 = std::chrono::steady_clock::now();
            for (uint32_t i = 0; i < sprite_count; i++) {
                const Ps3RsxSpriteQuad& s = sprites[i];
                u8 p = s.prio & 7;
                float x0 = (s.x0 * (1.0f / 256.0f) - 1.0f) * inv_wide;
                float x1 = (s.x1 * (1.0f / 256.0f) - 1.0f) * inv_wide;
                float y0 = 1.0f - s.y0 * (1.0f / 224.0f), y1 = 1.0f - s.y1 * (1.0f / 224.0f);
                float z = sprite_zsort ? (1.0f - s.z) : s.z;
                u8 b4 = s.is4bpp ? 1 : 0;
                float fl = b4 ? 1.0f : 0.0f;
                auto& b = band[p];
                u32 vfirst = (u32)b.size();
                u8 bl = s.blend ? 1 : 0;
                if (!spr_runs[p].empty() && spr_runs[p].back().blend == bl && (!g_spr_spec_ok || spr_runs[p].back().is4bpp == b4))
                    spr_runs[p].back().count += 4;
                else
                    spr_runs[p].push_back({vfirst, 4, bl, b4});
                b.push_back({x0, y0, z, 1.0f, s.u0, s.v0, s.code, s.colorBase, fl, 0.0f});
                b.push_back({x1, y0, z, 1.0f, s.u1, s.v0, s.code, s.colorBase, fl, 0.0f});
                b.push_back({x1, y1, z, 1.0f, s.u1, s.v1, s.code, s.colorBase, fl, 0.0f});
                b.push_back({x0, y1, z, 1.0f, s.u0, s.v1, s.code, s.colorBase, fl, 0.0f});
            }
            for (int p = 0; p < 8; p++) {
                if (!band[p].empty()) {
                    spr_vtx_off[p] = alloc_vtx(band[p].data(), (u32)(band[p].size() * sizeof(SV)));
                }
            }
            g_p_spr += std::chrono::duration<double>(std::chrono::steady_clock::now() - t0).count();
        }

        auto draw_tm = [&](int tm, bool front_pass) {
            const Ps3RsxTileLayer& L = layers[tm];
            // Detect pure-scroll / vertical-affine layer (no mosaic, incxy==0, constant incxx & linear sy)
            const s32 sx0 = (s32)L.roz[0], sy0 = (s32)L.roz[1];
            const s32 ix  = (s32)L.roz[2], iy  = (s32)L.roz[3];
            const s32 dsy = (s32)L.roz[5] - sy0;
            bool fast_ok = (L.mosaic == 0 && iy == 0);
            if (fast_ok) {
                for (int y = 1; y < 448; y++) {
                    if ((s32)L.roz[y * 4 + 0] != sx0 ||
                        (s32)L.roz[y * 4 + 1] != sy0 + y * dsy ||
                        (s32)L.roz[y * 4 + 2] != ix ||
                        (s32)L.roz[y * 4 + 3] != 0) {
                        fast_ok = false;
                        break;
                    }
                }
            }
            const int big16 = (L.tile_size >= 12) ? 1 : 0;
            const int bpp8  = L.bpp8 ? 1 : 0;
            const int var   = (fast_ok ? 4 : 0) | (big16 << 1) | bpp8;
            const TileSpec& ts = g_tm_spec[var];
            u32 fp_off = g_tm_fp_off[tm] ? g_tm_fp_off[tm] : g_sh_tile.fp_off;
            if (g_tm_fp_slot[tm] && ts.ucode_src && g_tm_slot_var[tm] != var) {
                memcpy(g_tm_fp_slot[tm], ts.ucode_src, ts.size);
                g_tm_slot_var[tm] = var;
            }
            rsxSetDepthTestEnable(g_ctx, GCM_FALSE);
            rsxSetDepthWriteEnable(g_ctx, GCM_FALSE);
            rsxSetBlendEnable(g_ctx, L.blend_mode > 1 ? GCM_TRUE : GCM_FALSE);
            if (L.blend_mode == 2) {
                rsxSetBlendEquation(g_ctx, GCM_FUNC_ADD, GCM_FUNC_ADD);
                if (front_pass)
                    rsxSetBlendFunc(g_ctx, GCM_ONE, GCM_ONE, GCM_ZERO, GCM_ONE);
                else
                    rsxSetBlendFunc(g_ctx, GCM_ONE, GCM_ONE, GCM_ONE, GCM_ZERO);
            } else if (L.blend_mode == 3) {
                rsxSetBlendEquation(g_ctx, GCM_FUNC_ADD, GCM_FUNC_ADD);
                if (front_pass)
                    rsxSetBlendFunc(g_ctx, GCM_SRC_ALPHA, GCM_ONE_MINUS_SRC_ALPHA, GCM_ONE, GCM_ONE_MINUS_SRC_ALPHA);
                else
                    rsxSetBlendFunc(g_ctx, GCM_SRC_ALPHA, GCM_ONE_MINUS_SRC_ALPHA, GCM_ONE, GCM_ZERO);
            }
            rsxLoadVertexProgram(g_ctx, g_sh_tile.vp, g_sh_tile.vp_ucode);
            rsxLoadFragmentProgramLocation(g_ctx, ts.fp, fp_off, GCM_LOCATION_RSX);
            bind_tex(0, g_scrtile_off, 4096, 4096, 4096 * 4, GCM_TEXTURE_FORMAT_A8R8G8B8);
            u16 tm_tw = (u16)L.cols, tm_th = (u16)(16384 / L.cols);
            bind_tex(1, g_tm_off[tm],  tm_tw, tm_th, tm_tw * 4, GCM_TEXTURE_FORMAT_A8R8G8B8);
            bind_tex(2, g_pal2d_off,   4096, 3, 4096 * 4, GCM_TEXTURE_FORMAT_A8R8G8B8);
            if (!fast_ok) bind_tex(3, g_roz_off[tm], 4, 448, 4 * 4, GCM_TEXTURE_FORMAT_A8R8G8B8);

            const f32 rows = (f32)(L.tm_h / L.tile_size);
            const f32 mos  = (f32)(L.mosaic + 1);
            f32 u0[4] = {(f32)L.tm_w, (f32)L.tm_h, 1.0f / (f32)L.tm_w, 1.0f / (f32)L.tm_h};
            f32 u1[4] = {1.0f / (f32)L.cols, (f32)L.wrap, ((f32)L.clut_row + 0.5f) / 3.0f, mos};
            f32 u2[4] = {1.0f / mos, 1.0f / rows, 1.0f / (f32)L.num_elements, (f32)L.num_elements};
            f32 u3[4] = {(f32)L.granularity, (f32)L.num_colors, 1.0f / (f32)L.num_colors, (L.blend_mode == 3) ? 0.5f : 1.0f};
            if (ts.u0) rsxSetFragmentProgramParameter(g_ctx, ts.fp, ts.u0, u0, fp_off, GCM_LOCATION_RSX);
            if (ts.u1) rsxSetFragmentProgramParameter(g_ctx, ts.fp, ts.u1, u1, fp_off, GCM_LOCATION_RSX);
            if (ts.u2) rsxSetFragmentProgramParameter(g_ctx, ts.fp, ts.u2, u2, fp_off, GCM_LOCATION_RSX);
            if (ts.u3) rsxSetFragmentProgramParameter(g_ctx, ts.fp, ts.u3, u3, fp_off, GCM_LOCATION_RSX);
            if (fast_ok && ts.u4) {
                s32 wx0 = sx0, wy0 = sy0;
                if (L.wrap && (L.tm_w & (L.tm_w - 1)) == 0 && (L.tm_h & (L.tm_h - 1)) == 0) {
                    wx0 &= (L.tm_w << 16) - 1;
                    wy0 &= (L.tm_h << 16) - 1;
                }
                f32 u4[4] = {
                    (f32)wx0 * (1.0f / 65536.0f),
                    (f32)wy0 * (1.0f / 65536.0f),
                    (f32)ix  * (1.0f / 65536.0f),
                    (f32)dsy * (1.0f / 65536.0f),
                };
                rsxSetFragmentProgramParameter(g_ctx, ts.fp, ts.u4, u4, fp_off, GCM_LOCATION_RSX);
            }

            const float tm_u0 = wide_active ? (1.0f - wide_k) * 0.5f : 0.0f;
            const float tm_u1 = wide_active ? (1.0f + wide_k) * 0.5f : 1.0f;
            draw_fullscreen_quad(-1.0f, 1.0f, 1.0f, -1.0f, tm_u0, 0.0f, tm_u1, 1.0f);
            step_chk("tm_draw");
        };

        auto draw_spr_band = [&](int p, bool front_pass) {
            if (spr_runs[p].empty()) return;
            rsxSetDepthTestEnable(g_ctx, GCM_TRUE);
            rsxSetDepthWriteEnable(g_ctx, GCM_TRUE);
            rsxSetDepthFunc(g_ctx, sprite_zsort ? GCM_LEQUAL : GCM_LESS);
            rsxLoadVertexProgram(g_ctx, g_sh_sprite.vp, g_sh_sprite.vp_ucode);
            if (!g_spr_spec_ok) {
                rsxLoadFragmentProgramLocation(g_ctx, g_sh_sprite.fp, g_sh_sprite.fp_off, GCM_LOCATION_RSX);
                f32 ua[4] = {sprite_blend_half ? 0.5f : 1.0f, 0.0f, 0.0f, 0.0f};
                if (g_spr_alpha) rsxSetFragmentProgramParameter(g_ctx, g_sh_sprite.fp, g_spr_alpha, ua, g_sh_sprite.fp_off, GCM_LOCATION_RSX);
            }
            bind_tex(0, g_sprtile_off, 4096, 4096, 4096 * 4, GCM_TEXTURE_FORMAT_A8R8G8B8);
            bind_tex(1, g_pal2d_off,   4096, 3, 4096 * 4, GCM_TEXTURE_FORMAT_A8R8G8B8);
            u32 off = spr_vtx_off[p];
            if (off == 0xFFFFFFFFu) return;
            rsxBindVertexArrayAttrib(g_ctx, GCM_VERTEX_ATTRIB_POS,  0, off,      sizeof(SV), 4, GCM_VERTEX_DATA_TYPE_F32, GCM_LOCATION_CELL);
            rsxBindVertexArrayAttrib(g_ctx, GCM_VERTEX_ATTRIB_TEX0, 0, off + 16, sizeof(SV), 2, GCM_VERTEX_DATA_TYPE_F32, GCM_LOCATION_CELL);
            rsxBindVertexArrayAttrib(g_ctx, GCM_VERTEX_ATTRIB_TEX1, 0, off + 24, sizeof(SV), 4, GCM_VERTEX_DATA_TYPE_F32, GCM_LOCATION_CELL);
            u8 bound_spr_var = 255;
            f32 ua[4] = {sprite_blend_half ? 0.5f : 1.0f, 0.0f, 0.0f, 0.0f};
            for (const SprRun& r : spr_runs[p]) {
                if (g_spr_spec_ok && r.is4bpp != bound_spr_var) {
                    const int v = r.is4bpp ? 1 : 0;
                    const ShaderPair& sp = g_sh_spr_spec[v];
                    rsxLoadFragmentProgramLocation(g_ctx, sp.fp, sp.fp_off, GCM_LOCATION_RSX);
                    if (g_spr_spec_alpha[v]) rsxSetFragmentProgramParameter(g_ctx, sp.fp, g_spr_spec_alpha[v], ua, sp.fp_off, GCM_LOCATION_RSX);
                    bound_spr_var = r.is4bpp;
                }
                if (r.blend) {
                    rsxSetBlendEnable(g_ctx, GCM_TRUE);
                    rsxSetBlendEquation(g_ctx, GCM_FUNC_ADD, GCM_FUNC_ADD);
                    if (sprite_blend_half) {
                        if (front_pass)
                            rsxSetBlendFunc(g_ctx, GCM_SRC_ALPHA, GCM_ONE_MINUS_SRC_ALPHA, GCM_ONE, GCM_ONE_MINUS_SRC_ALPHA);
                        else
                            rsxSetBlendFunc(g_ctx, GCM_SRC_ALPHA, GCM_ONE_MINUS_SRC_ALPHA, GCM_ONE, GCM_ZERO);
                    } else {
                        if (front_pass)
                            rsxSetBlendFunc(g_ctx, GCM_ONE, GCM_ONE, GCM_ZERO, GCM_ONE);
                        else
                            rsxSetBlendFunc(g_ctx, GCM_ONE, GCM_ONE, GCM_ONE, GCM_ZERO);
                    }
                } else {
                    rsxSetBlendEnable(g_ctx, GCM_FALSE);
                }
                rsxDrawVertexArray(g_ctx, GCM_TYPE_QUADS, r.first, r.count);
            }
            step_chk("spr_draw");
        };

        int sx = std::max<int>(0, std::min<int>(SRC_W - 1, min_x));
        int sy = std::max<int>(0, std::min<int>(SRC_H - 1, min_y));
        int sw = std::max<int>(1, std::min<int>(SRC_W - sx, max_x - sx + 1));
        int sh = std::max<int>(1, std::min<int>(SRC_H - sy, max_y - sy + 1));

        if (sc > 1 && g_rt1x_back && g_rt1x_front && g_rt1x_depth) {
            // Hybrid v37 pipeline: 2D tilemaps & sprites run at exact native 1x (512x448),
            // while 3D polygons run at FULL Nx (1024x1024 / 1536x1536)!
            // Cuts 2D fillrate by 4x (2x mode) / 9x (3x mode) with ZERO 2D/3D quality loss.
            bool has_front = false;
            for (int tm = 0; tm < 4; tm++)
                if (layer_enabled[tm] && layer_prio[tm] <= 0x0F) has_front = true;
            for (int p = 0; p <= 3; p++)
                if (!spr_runs[p].empty()) has_front = true;

            // Back 2D pass (1x)
            set_rt(g_rt1x_back_off, SRC_W * 4, g_rt1x_depth_off, SRC_W * 4, SRC_W, SRC_H);
            rsxSetClearColor(g_ctx, 0xFF000000u | (fill_rgb & 0x00FFFFFFu));
            rsxSetClearDepthStencil(g_ctx, 0xFFFFFF00u);
            rsxClearSurface(g_ctx, GCM_CLEAR_R | GCM_CLEAR_G | GCM_CLEAR_B | GCM_CLEAR_A | GCM_CLEAR_Z | GCM_CLEAR_S);
            rsxSetScissor(g_ctx, (u16)sx, (u16)sy, (u16)sw, (u16)sh);
            for (int prio = 0x1F; prio >= 0x10; prio--) {
                for (int tm = 0; tm < 4; tm++)
                    if (layer_enabled[tm] && layer_prio[tm] == prio) draw_tm(tm, false);
                if ((prio & 3) == 0) draw_spr_band(prio >> 2, false);
            }

            // Front 2D pass (1x, transparent Porter-Duff premultiplied)
            if (has_front) {
                set_rt(g_rt1x_front_off, SRC_W * 4, g_rt1x_depth_off, SRC_W * 4, SRC_W, SRC_H);
                rsxSetClearColor(g_ctx, 0x00000000u);
                rsxSetClearDepthStencil(g_ctx, 0xFFFFFF00u);
                rsxClearSurface(g_ctx, GCM_CLEAR_R | GCM_CLEAR_G | GCM_CLEAR_B | GCM_CLEAR_A | GCM_CLEAR_Z | GCM_CLEAR_S);
                rsxSetScissor(g_ctx, (u16)sx, (u16)sy, (u16)sw, (u16)sh);
                for (int prio = 0x0F; prio >= 0x00; prio--) {
                    for (int tm = 0; tm < 4; tm++)
                        if (layer_enabled[tm] && layer_prio[tm] == prio) draw_tm(tm, true);
                    if ((prio & 3) == 0) draw_spr_band(prio >> 2, true);
                }
            }

            // Composite back (1x nearest) + 3D (FULL Nx!) + front (1x nearest Porter-Duff) onto g_rt_color (Nx)
            set_rt(g_rt_color_off, rt_pitch, g_rt_depth_off, rt_pitch, (u16)rt_w, (u16)rt_h);
            rsxSetScissor(g_ctx, 0, 0, (u16)rt_w, (u16)rt_h);
            rsxSetDepthTestEnable(g_ctx, GCM_FALSE);
            rsxSetDepthWriteEnable(g_ctx, GCM_FALSE);
            rsxLoadVertexProgram(g_ctx, g_sh_blit.vp, g_sh_blit.vp_ucode);
            rsxLoadFragmentProgramLocation(g_ctx, g_sh_blit.fp, g_sh_blit.fp_off, GCM_LOCATION_RSX);

            rsxSetBlendEnable(g_ctx, GCM_FALSE);
            bind_tex(0, g_rt1x_back_off, SRC_W, SRC_H, SRC_W * 4, GCM_TEXTURE_FORMAT_A8R8G8B8);
            draw_fullscreen_quad(-1.0f, 1.0f, 1.0f, -1.0f, 0.0f, 0.0f, 1.0f, 1.0f);

            if (enable_3d) {
                rsxSetBlendEnable(g_ctx, GCM_TRUE);
                rsxSetBlendEquation(g_ctx, GCM_FUNC_ADD, GCM_FUNC_ADD);
                rsxSetBlendFunc(g_ctx, GCM_SRC_ALPHA, GCM_ONE_MINUS_SRC_ALPHA, GCM_ONE, GCM_ZERO);
                bind_tex(0, g_rt3d_color_off, (u16)rt3d_sz, (u16)rt3d_sz, (u32)(rt3d_sz * 4), GCM_TEXTURE_FORMAT_A8R8G8B8,
                         GCM_TEXTURE_REPEAT, GCM_TEXTURE_CLAMP_TO_EDGE);
                float uoff = (float)(xscroll_3d & 511) / 512.0f;
                float dy0 = 1.0f - (float)sy / (SRC_H * 0.5f);
                float dy1 = 1.0f - (float)(sy + sh) / (SRC_H * 0.5f);
                draw_fullscreen_quad(-1.0f, dy0, 1.0f, dy1, uoff, 0.0f, uoff + 1.0f, 1.0f);
                step_chk("comp_3d");
            }

            if (has_front) {
                rsxSetBlendEnable(g_ctx, GCM_TRUE);
                rsxSetBlendEquation(g_ctx, GCM_FUNC_ADD, GCM_FUNC_ADD);
                rsxSetBlendFunc(g_ctx, GCM_ONE, GCM_ONE_MINUS_SRC_ALPHA, GCM_ONE, GCM_ZERO);
                bind_tex(0, g_rt1x_front_off, SRC_W, SRC_H, SRC_W * 4, GCM_TEXTURE_FORMAT_A8R8G8B8);
                draw_fullscreen_quad(-1.0f, 1.0f, 1.0f, -1.0f, 0.0f, 0.0f, 1.0f, 1.0f);
                step_chk("comp_front");
            }
        } else {
            // Exact native 1x single-pass path (unchanged from v35!)
            rsxSetScissor(g_ctx, (u16)(sx * sc), (u16)(sy * sc), (u16)(sw * sc), (u16)(sh * sc));

            // Back layers (0x1F..0x10)
            for (int prio = 0x1F; prio >= 0x10; prio--) {
                for (int tm = 0; tm < 4; tm++)
                    if (layer_enabled[tm] && layer_prio[tm] == prio) draw_tm(tm, false);
                if ((prio & 3) == 0) draw_spr_band(prio >> 2, false);
            }

            // Composite 3D layer (g_rt3d_color with horizontal wrap for xscroll_3d!)
            if (enable_3d) {
                rsxSetDepthTestEnable(g_ctx, GCM_FALSE);
                rsxSetDepthWriteEnable(g_ctx, GCM_FALSE);
                rsxSetBlendEnable(g_ctx, GCM_TRUE);
                rsxSetBlendEquation(g_ctx, GCM_FUNC_ADD, GCM_FUNC_ADD);
                rsxSetBlendFunc(g_ctx, GCM_SRC_ALPHA, GCM_ONE_MINUS_SRC_ALPHA, GCM_ONE, GCM_ZERO);
                rsxLoadVertexProgram(g_ctx, g_sh_blit.vp, g_sh_blit.vp_ucode);
                rsxLoadFragmentProgramLocation(g_ctx, g_sh_blit.fp, g_sh_blit.fp_off, GCM_LOCATION_RSX);
                bind_tex(0, g_rt3d_color_off, (u16)rt3d_sz, (u16)rt3d_sz, (u32)(rt3d_sz * 4), GCM_TEXTURE_FORMAT_A8R8G8B8,
                         GCM_TEXTURE_REPEAT, GCM_TEXTURE_CLAMP_TO_EDGE);
                float uoff = (float)(xscroll_3d & 511) / 512.0f;
                float dy0 = 1.0f - (float)sy / (SRC_H * 0.5f);
                float dy1 = 1.0f - (float)(sy + sh) / (SRC_H * 0.5f);
                draw_fullscreen_quad(-1.0f, dy0, 1.0f, dy1, uoff, 0.0f, uoff + 1.0f, 1.0f);
                step_chk("comp_3d");
            }

            // Front layers (0x0F..0x00)
            for (int prio = 0x0F; prio >= 0x00; prio--) {
                for (int tm = 0; tm < 4; tm++)
                    if (layer_enabled[tm] && layer_prio[tm] == prio) draw_tm(tm, false);
                if ((prio & 3) == 0) draw_spr_band(prio >> 2, false);
            }
        }
    }

    // 4. Optional debug overlay drawn onto g_rt_color (rt_w x rt_h, matching g_rt_depth!)
    //    BEFORE scaling to 1920x1080 -> fixes mismatched depth buffer surface on NV40 RSX!
    if (g_overlay_on) {
        build_overlay_strip(g_ovl_cpu, SRC_W, OVL_H);
        memcpy(g_ovl_vram, g_ovl_cpu, SRC_W * 4 * OVL_H);
        set_rt(g_rt_color_off, rt_pitch, g_rt_depth_off, rt_pitch, (u16)rt_w, (u16)rt_h);
        rsxSetDepthTestEnable(g_ctx, GCM_FALSE);
        rsxSetDepthWriteEnable(g_ctx, GCM_FALSE);
        rsxSetBlendEnable(g_ctx, GCM_TRUE);
        rsxSetBlendEquation(g_ctx, GCM_FUNC_ADD, GCM_FUNC_ADD);
        rsxSetBlendFunc(g_ctx, GCM_SRC_ALPHA, GCM_ONE_MINUS_SRC_ALPHA, GCM_ONE, GCM_ZERO);
        rsxLoadVertexProgram(g_ctx, g_sh_blit.vp, g_sh_blit.vp_ucode);
        rsxLoadFragmentProgramLocation(g_ctx, g_sh_blit.fp, g_sh_blit.fp_off, GCM_LOCATION_RSX);
        bind_tex(0, g_ovl_off, SRC_W, OVL_H, SRC_W * 4, GCM_TEXTURE_FORMAT_A8R8G8B8);
        float oy1 = 1.0f - (float)OVL_H / (SRC_H * 0.5f);
        draw_fullscreen_quad(-1.0f, 1.0f, 1.0f, oy1, 0.0f, 0.0f, 1.0f, 1.0f);
        step_chk("overlay");
    }

    // 5. Present (rt_w x rt_h) -> display buffer (4:3 pillarbox or 16:9 wide, optional CRT filter)
    auto present_rt = [&](int pr_w, int pr_h) {
        if (wide_active != g_last_wide_active) g_disp_clear_cnt = 2;
        uint32_t out_w, out_h;
        int16_t out_x, out_y;
        if (wide_active) {
            out_w = g_disp_w; out_h = g_disp_h;
            out_x = 0; out_y = 0;
        } else {
            out_h = g_disp_h;
            out_w = (out_h * 4u) / 3u;
            if (out_w > g_disp_w) { out_w = g_disp_w; out_h = (out_w * 3u) / 4u; }
            out_x = (int16_t)((g_disp_w - out_w) / 2u);
            out_y = (int16_t)((g_disp_h - out_h) / 2u);
        }

        if (g_disp_clear_cnt > 0) {
            set_rt(g_disp_off[g_cur_fb], g_disp_pitch, g_disp_depth_off, g_disp_pitch, (u16)g_disp_w, (u16)g_disp_h);
            rsxSetScissor(g_ctx, 0, 0, (u16)g_disp_w, (u16)g_disp_h);
            rsxSetClearColor(g_ctx, 0xFF000000u);
            rsxClearSurface(g_ctx, GCM_CLEAR_R | GCM_CLEAR_G | GCM_CLEAR_B | GCM_CLEAR_A);
            g_disp_clear_cnt--;
        }

        if (g_crt_mode > 0 && g_crt_mode <= 3 && g_crt_sh_ok) {
            const ShaderPair& sp = g_sh_post[g_crt_mode - 1];
            set_rt(g_disp_off[g_cur_fb], g_disp_pitch, g_disp_depth_off, g_disp_pitch, (u16)g_disp_w, (u16)g_disp_h);
            rsxSetScissor(g_ctx, (u16)out_x, (u16)out_y, (u16)out_w, (u16)out_h);
            rsxSetDepthTestEnable(g_ctx, GCM_FALSE);
            rsxSetDepthWriteEnable(g_ctx, GCM_FALSE);
            rsxSetBlendEnable(g_ctx, GCM_FALSE);
            rsxLoadVertexProgram(g_ctx, sp.vp, sp.vp_ucode);
            rsxLoadFragmentProgramLocation(g_ctx, sp.fp, sp.fp_off, GCM_LOCATION_RSX);
            // Horizontal bilinear required by post.fcg smoothstepped pixel center sampling!
            bind_tex(0, g_rt_color_off, (u16)pr_w, (u16)pr_h, rt_pitch,
                     GCM_TEXTURE_FORMAT_A8R8G8B8, GCM_TEXTURE_CLAMP_TO_EDGE, GCM_TEXTURE_CLAMP_TO_EDGE, true);

            const float nx0 = (float)out_x / ((float)g_disp_w * 0.5f) - 1.0f;
            const float nx1 = (float)(out_x + out_w) / ((float)g_disp_w * 0.5f) - 1.0f;
            const float ny0 = 1.0f - (float)out_y / ((float)g_disp_h * 0.5f);
            const float ny1 = 1.0f - (float)(out_y + out_h) / ((float)g_disp_h * 0.5f);
            // Consumer 240p CRT TV scanline grid (4.5 px/line at 1080p, scan_fade=1.0).
            const float tx = 1.0f / (float)pr_w;
            const float ty = 1.0f / 240.0f;
            struct PV {
                float x, y;
                float u, v;
                float tex_x, tex_y;
                float pic_x, pic_y;
                float m0[4], m1[4], m2[4];
            };
            static_assert(sizeof(PV) == 80, "PV stride must be 80B");
            const PV q[4] = {
                { nx0, ny0, 0.0f, 0.0f, tx, ty, 0.0f, 0.0f, {1,0,0,1}, {0,1,0,1}, {0,0,1,0} },
                { nx1, ny0, 1.0f, 0.0f, tx, ty, 1.0f, 0.0f, {1,0,0,1}, {0,1,0,1}, {0,0,1,0} },
                { nx1, ny1, 1.0f, 1.0f, tx, ty, 1.0f, 1.0f, {1,0,0,1}, {0,1,0,1}, {0,0,1,0} },
                { nx0, ny1, 0.0f, 1.0f, tx, ty, 0.0f, 1.0f, {1,0,0,1}, {0,1,0,1}, {0,0,1,0} },
            };
            u32 off = alloc_vtx(q, sizeof(q));
            if (off != 0xFFFFFFFFu) {
                rsxBindVertexArrayAttrib(g_ctx, GCM_VERTEX_ATTRIB_POS,  0, off + 0,  sizeof(PV), 2, GCM_VERTEX_DATA_TYPE_F32, GCM_LOCATION_CELL);
                rsxBindVertexArrayAttrib(g_ctx, GCM_VERTEX_ATTRIB_TEX0, 0, off + 8,  sizeof(PV), 2, GCM_VERTEX_DATA_TYPE_F32, GCM_LOCATION_CELL);
                rsxBindVertexArrayAttrib(g_ctx, GCM_VERTEX_ATTRIB_TEX1, 0, off + 16, sizeof(PV), 2, GCM_VERTEX_DATA_TYPE_F32, GCM_LOCATION_CELL);
                rsxBindVertexArrayAttrib(g_ctx, GCM_VERTEX_ATTRIB_TEX2, 0, off + 24, sizeof(PV), 2, GCM_VERTEX_DATA_TYPE_F32, GCM_LOCATION_CELL);
                rsxBindVertexArrayAttrib(g_ctx, GCM_VERTEX_ATTRIB_TEX3, 0, off + 32, sizeof(PV), 4, GCM_VERTEX_DATA_TYPE_F32, GCM_LOCATION_CELL);
                rsxBindVertexArrayAttrib(g_ctx, GCM_VERTEX_ATTRIB_TEX4, 0, off + 48, sizeof(PV), 4, GCM_VERTEX_DATA_TYPE_F32, GCM_LOCATION_CELL);
                rsxBindVertexArrayAttrib(g_ctx, GCM_VERTEX_ATTRIB_TEX5, 0, off + 64, sizeof(PV), 4, GCM_VERTEX_DATA_TYPE_F32, GCM_LOCATION_CELL);
                rsxDrawVertexArray(g_ctx, GCM_TYPE_QUADS, 0, 4);
                rsxBindVertexArrayAttrib(g_ctx, GCM_VERTEX_ATTRIB_TEX1, 0, 0, 0, 0, GCM_VERTEX_DATA_TYPE_F32, GCM_LOCATION_RSX);
                rsxBindVertexArrayAttrib(g_ctx, GCM_VERTEX_ATTRIB_TEX2, 0, 0, 0, 0, GCM_VERTEX_DATA_TYPE_F32, GCM_LOCATION_RSX);
                rsxBindVertexArrayAttrib(g_ctx, GCM_VERTEX_ATTRIB_TEX3, 0, 0, 0, 0, GCM_VERTEX_DATA_TYPE_F32, GCM_LOCATION_RSX);
                rsxBindVertexArrayAttrib(g_ctx, GCM_VERTEX_ATTRIB_TEX4, 0, 0, 0, 0, GCM_VERTEX_DATA_TYPE_F32, GCM_LOCATION_RSX);
                rsxBindVertexArrayAttrib(g_ctx, GCM_VERTEX_ATTRIB_TEX5, 0, 0, 0, 0, GCM_VERTEX_DATA_TYPE_F32, GCM_LOCATION_RSX);
            }
            step_chk("crt_post");
        } else {
            gcmTransferScale scale;
            memset(&scale, 0, sizeof(scale));
            scale.conversion = GCM_TRANSFER_CONVERSION_TRUNCATE;
            scale.format = GCM_TRANSFER_SCALE_FORMAT_X8R8G8B8;
            scale.operation = GCM_TRANSFER_OPERATION_SRCCOPY;
            scale.clipX = out_x; scale.clipY = out_y; scale.clipW = (u16)out_w; scale.clipH = (u16)out_h;
            scale.outX = out_x; scale.outY = out_y; scale.outW = (u16)out_w; scale.outH = (u16)out_h;
            scale.ratioX = fix_12_20((float)pr_w / (float)out_w);
            scale.ratioY = fix_12_20((float)pr_h / (float)out_h);
            scale.inW = (u16)pr_w; scale.inH = (u16)pr_h; scale.pitch = (u16)rt_pitch;
            scale.origin = GCM_TRANSFER_ORIGIN_CORNER;
            scale.interp = GCM_TRANSFER_INTERPOLATOR_LINEAR;
            scale.offset = g_rt_color_off;
            gcmTransferSurface surf;
            memset(&surf, 0, sizeof(surf));
            surf.format = GCM_TRANSFER_SURFACE_FORMAT_A8R8G8B8;
            surf.pitch = (u16)g_disp_pitch;
            surf.offset = g_disp_off[g_cur_fb];
            rsxSetTransferScaleSurface(g_ctx, &scale, &surf);
            step_chk("scale_1080p");
        }
    };
    present_rt(rt_w, rt_h);
    g_last_rt_valid = true;
    g_last_rendered_sc = sc;
    g_last_wide_active = wide_active;

    flip_fb(g_cur_fb);
    g_cur_fb ^= 1u;
    g_p_submit += std::chrono::duration<double>(std::chrono::steady_clock::now() - t_all).count();
#else
    (void)fill_rgb; (void)screen_dis; (void)pal_main_4096; (void)pal_fade0_4096; (void)pal_fade1_4096;
    (void)pal_3d_65536; (void)pal_dirty; (void)enable_3d; (void)pal3d_base; (void)xscroll_3d;
    (void)min_x; (void)max_x; (void)min_y; (void)max_y; (void)layer_prio; (void)layer_enabled;
    (void)layers; (void)sprites; (void)sprite_count; (void)sprite_zsort; (void)sprite_blend_half;
#endif
}

void ps3_rsx_present(const uint32_t* rgb512x448, int w, int h) {
#ifdef __lv2ppu__
    if (!g_ready || !rgb512x448 || w <= 0 || h <= 0) return;
    if (!g_first_fb) wait_flip();
    else g_first_fb = false;
    const int cw = (w > SRC_W) ? SRC_W : w;
    const int ch = (h > SRC_H) ? SRC_H : h;
    for (int y = 0; y < ch; y++) {
        const uint32_t* src = rgb512x448 + y * w;
        uint32_t* dst = g_stage_buf + y * SRC_W;
        for (int x = 0; x < cw; x++) dst[x] = 0xFF000000u | (src[x] & 0x00FFFFFFu);
    }
    memcpy(g_src_buf, g_stage_buf, SRC_W * 4 * SRC_H);
    uint32_t out_h = g_disp_h;
    uint32_t out_w = (out_h * 4u) / 3u;
    if (out_w > g_disp_w) { out_w = g_disp_w; out_h = (out_w * 3u) / 4u; }
    int16_t out_x = (int16_t)((g_disp_w - out_w) / 2u);
    int16_t out_y = (int16_t)((g_disp_h - out_h) / 2u);
    gcmTransferScale scale;
    memset(&scale, 0, sizeof(scale));
    scale.conversion = GCM_TRANSFER_CONVERSION_TRUNCATE;
    scale.format = GCM_TRANSFER_SCALE_FORMAT_X8R8G8B8;
    scale.operation = GCM_TRANSFER_OPERATION_SRCCOPY;
    scale.clipX = out_x; scale.clipY = out_y; scale.clipW = (u16)out_w; scale.clipH = (u16)out_h;
    scale.outX = out_x; scale.outY = out_y; scale.outW = (u16)out_w; scale.outH = (u16)out_h;
    scale.ratioX = fix_12_20((float)cw / (float)out_w);
    scale.ratioY = fix_12_20((float)ch / (float)out_h);
    scale.inW = (u16)cw; scale.inH = (u16)ch; scale.pitch = SRC_W * 4;
    scale.origin = GCM_TRANSFER_ORIGIN_CORNER;
    scale.interp = GCM_TRANSFER_INTERPOLATOR_LINEAR;
    scale.offset = g_src_off;
    gcmTransferSurface surf;
    memset(&surf, 0, sizeof(surf));
    surf.format = GCM_TRANSFER_SURFACE_FORMAT_A8R8G8B8;
    surf.pitch = (u16)g_disp_pitch;
    surf.offset = g_disp_off[g_cur_fb];
    rsxSetTransferScaleSurface(g_ctx, &scale, &surf);
    flip_fb(g_cur_fb);
    g_cur_fb ^= 1u;
#else
    (void)rgb512x448; (void)w; (void)h;
#endif
}

// ---- Quick Menu API (SELECT + START) ----
void ps3_menu_toggle(void) {
    g_menu_open = !g_menu_open;
    PS3_LOGI("menu", "quick menu %s (res=%dx max=%dx)", g_menu_open ? "OPEN" : "CLOSE", g_res_scale, g_max_res_scale);
}

bool ps3_menu_is_open(void) {
    return g_menu_open;
}

int ps3_menu_get_res_scale(void) {
    return g_res_scale;
}

void ps3_menu_set_res_scale(int sc) {
    if (g_crt_mode > 0) sc = 1; // CRT filters lock resolution to 1x for locked 60 FPS
    if (sc < 1) sc = 1;
    if (sc > g_max_res_scale) sc = g_max_res_scale;
    if (sc != g_res_scale) {
        g_res_scale = sc;
        g_3d_clear_pending = true;
        PS3_LOGI("menu", "game resolution changed to %dx (%dx%d, 3D %dx%d)",
                 g_res_scale, SRC_W * g_res_scale, SRC_H * g_res_scale,
                 512 * g_res_scale, 512 * g_res_scale);
    }
}

float ps3_rsx_update_wide_state(bool arena, bool full_vis) {
    bool scene = false;
    if (!g_wide_mode || !full_vis) {
        g_wide_hold = 0;
        scene = false;
    } else if (arena && !g_last_3d_clipped) {
        g_wide_hold = 30;
        scene = true;
    } else if (g_last_3d_tris == 0 && g_wide_hold > 0) {
        g_wide_hold--;
        scene = true;
    } else {
        g_wide_hold = 0;
        scene = false;
    }
    float k = 1.0f;
    if (scene && g_disp_h > 0) {
        float disp_k = ((float)g_disp_w / (float)g_disp_h) / (4.0f / 3.0f);
        if (disp_k > 1.001f) k = std::min(disp_k, 1.3333334f); // true 16:9
    }
    if (fabsf(k - g_cur_wide_k) > 0.001f) {
        g_disp_clear_cnt = 2;
        g_cur_wide_k = k;
        PS3_LOGI("wide", "aspect active: %s (k=%.3f arena=%d full_vis=%d hold=%d last_tris=%u clip=%d disp=%ux%u)",
                 (k > 1.001f) ? "16:9" : "4:3", k, arena ? 1 : 0, full_vis ? 1 : 0, g_wide_hold,
                 (unsigned)g_last_3d_tris, g_last_3d_clipped ? 1 : 0, g_disp_w, g_disp_h);
    } else if (g_wide_mode && k <= 1.001f && (g_dbg_frame % 120 == 0)) {
        PS3_LOGI("wide", "waiting 16:9 (arena=%d full_vis=%d hold=%d last_tris=%u clip=%d disp=%ux%u)",
                 arena ? 1 : 0, full_vis ? 1 : 0, g_wide_hold,
                 (unsigned)g_last_3d_tris, g_last_3d_clipped ? 1 : 0, g_disp_w, g_disp_h);
    }
    return k;
}

void ps3_input_pulse_test(int frames);

void ps3_menu_nav(int action) {
    // action: 1=UP, 2=DOWN, 3=LEFT, 4=RIGHT, 5=OK, 6=BACK
    extern volatile bool g_ps3_quit_requested;
    static const char* const kCrtNames[4] = { "OFF", "SCANLINE", "CRT-FLAT", "CRT-CURVE" };
    auto set_crt = [&](int mode) {
        g_crt_mode = mode & 3;
        g_disp_clear_cnt = 2;
        if (g_crt_mode > 0 && g_res_scale != 1) {
            g_res_scale = 1;
            g_3d_clear_pending = true;
            PS3_LOGI("menu", "CRT filter changed to %s (resolution locked to 1x)", kCrtNames[g_crt_mode]);
        } else {
            PS3_LOGI("menu", "CRT filter changed to %s", kCrtNames[g_crt_mode]);
        }
    };
    auto toggle_wide = [&]() {
        g_wide_mode ^= 1;
        g_disp_clear_cnt = 2;
        PS3_LOGI("menu", "aspect ratio changed to %s", g_wide_mode ? "16:9 WIDE" : "4:3");
    };
    switch (action) {
    case 1: g_menu_cursor = (g_menu_cursor + 4) % 5; break;
    case 2: g_menu_cursor = (g_menu_cursor + 1) % 5; break;
    case 3:
        if (g_menu_cursor == 0) {
            if (g_crt_mode == 0) {
                int next = g_res_scale - 1;
                if (next < 1) next = g_max_res_scale;
                ps3_menu_set_res_scale(next);
            }
        } else if (g_menu_cursor == 1) {
            set_crt(g_crt_mode + 3);
        } else if (g_menu_cursor == 2) {
            toggle_wide();
        }
        break;
    case 4:
        if (g_menu_cursor == 0) {
            if (g_crt_mode == 0) {
                int next = g_res_scale + 1;
                if (next > g_max_res_scale) next = 1;
                ps3_menu_set_res_scale(next);
            }
        } else if (g_menu_cursor == 1) {
            set_crt(g_crt_mode + 1);
        } else if (g_menu_cursor == 2) {
            toggle_wide();
        }
        break;
    case 5:
        if (g_menu_cursor == 0) {
            if (g_crt_mode == 0) {
                int next = g_res_scale + 1;
                if (next > g_max_res_scale) next = 1;
                ps3_menu_set_res_scale(next);
            }
        } else if (g_menu_cursor == 1) {
            set_crt(g_crt_mode + 1);
        } else if (g_menu_cursor == 2) {
            toggle_wide();
        } else if (g_menu_cursor == 3) {
            PS3_LOGI("menu", "SERVICE MENU selected -> pulsing arcade TEST button");
            g_menu_open = false;
            ps3_input_pulse_test(10);
        } else if (g_menu_cursor == 4) {
            PS3_LOGI("menu", "EXIT GAME selected -> clean exit requested");
            g_menu_open = false;
            g_ps3_quit_requested = true;
        }
        break;
    case 6:
        g_menu_open = false;
        PS3_LOGI("menu", "quick menu CLOSED");
        break;
    default: break;
    }
}

void ps3_rsx_present_quick_menu(void) {
#ifdef __lv2ppu__
    if (!g_ready || !g_menu_vram || !g_menu_cpu) return;
    if (!g_first_fb) wait_flip();
    else g_first_fb = false;

    // 1. Re-present the frozen last clean game frame (with live CRT filter preview!)
    if (g_last_rt_valid) {
        const int rt_w = SRC_W * g_last_rendered_sc;
        const int rt_h = SRC_H * g_last_rendered_sc;
        const u32 rt_pitch = rt_pitch_for_scale(g_last_rendered_sc);
        uint32_t out_w, out_h;
        int16_t out_x, out_y;
        if (g_last_wide_active) {
            out_w = g_disp_w; out_h = g_disp_h;
            out_x = 0; out_y = 0;
        } else {
            out_h = g_disp_h;
            out_w = (out_h * 4u) / 3u;
            if (out_w > g_disp_w) { out_w = g_disp_w; out_h = (out_w * 3u) / 4u; }
            out_x = (int16_t)((g_disp_w - out_w) / 2u);
            out_y = (int16_t)((g_disp_h - out_h) / 2u);
        }
        if (g_disp_clear_cnt > 0) {
            set_rt(g_disp_off[g_cur_fb], g_disp_pitch, g_disp_depth_off, g_disp_pitch, (u16)g_disp_w, (u16)g_disp_h);
            rsxSetScissor(g_ctx, 0, 0, (u16)g_disp_w, (u16)g_disp_h);
            rsxSetClearColor(g_ctx, 0xFF000000u);
            rsxClearSurface(g_ctx, GCM_CLEAR_R | GCM_CLEAR_G | GCM_CLEAR_B | GCM_CLEAR_A);
            g_disp_clear_cnt--;
        }
        if (g_crt_mode > 0 && g_crt_mode <= 3 && g_crt_sh_ok) {
            const ShaderPair& sp = g_sh_post[g_crt_mode - 1];
            set_rt(g_disp_off[g_cur_fb], g_disp_pitch, g_disp_depth_off, g_disp_pitch, (u16)g_disp_w, (u16)g_disp_h);
            rsxSetScissor(g_ctx, (u16)out_x, (u16)out_y, (u16)out_w, (u16)out_h);
            rsxSetDepthTestEnable(g_ctx, GCM_FALSE);
            rsxSetDepthWriteEnable(g_ctx, GCM_FALSE);
            rsxSetBlendEnable(g_ctx, GCM_FALSE);
            rsxLoadVertexProgram(g_ctx, sp.vp, sp.vp_ucode);
            rsxLoadFragmentProgramLocation(g_ctx, sp.fp, sp.fp_off, GCM_LOCATION_RSX);
            bind_tex(0, g_rt_color_off, (u16)rt_w, (u16)rt_h, rt_pitch,
                     GCM_TEXTURE_FORMAT_A8R8G8B8, GCM_TEXTURE_CLAMP_TO_EDGE, GCM_TEXTURE_CLAMP_TO_EDGE, true);
            const float nx0 = (float)out_x / ((float)g_disp_w * 0.5f) - 1.0f;
            const float nx1 = (float)(out_x + out_w) / ((float)g_disp_w * 0.5f) - 1.0f;
            const float ny0 = 1.0f - (float)out_y / ((float)g_disp_h * 0.5f);
            const float ny1 = 1.0f - (float)(out_y + out_h) / ((float)g_disp_h * 0.5f);
            const float tx = 1.0f / (float)rt_w;
            const float ty = 1.0f / 240.0f;
            struct PV { float x, y, u, v, tex_x, tex_y, pic_x, pic_y, m0[4], m1[4], m2[4]; };
            const PV q[4] = {
                { nx0, ny0, 0.0f, 0.0f, tx, ty, 0.0f, 0.0f, {1,0,0,1}, {0,1,0,1}, {0,0,1,0} },
                { nx1, ny0, 1.0f, 0.0f, tx, ty, 1.0f, 0.0f, {1,0,0,1}, {0,1,0,1}, {0,0,1,0} },
                { nx1, ny1, 1.0f, 1.0f, tx, ty, 1.0f, 1.0f, {1,0,0,1}, {0,1,0,1}, {0,0,1,0} },
                { nx0, ny1, 0.0f, 1.0f, tx, ty, 0.0f, 1.0f, {1,0,0,1}, {0,1,0,1}, {0,0,1,0} },
            };
            u32 saved_pos = g_vtx_pos;
            if (g_vtx_pos + sizeof(q) > VTX_RING_BYTES) g_vtx_pos = 0;
            u32 off = alloc_vtx(q, sizeof(q));
            if (off != 0xFFFFFFFFu) {
                rsxBindVertexArrayAttrib(g_ctx, GCM_VERTEX_ATTRIB_POS,  0, off + 0,  sizeof(PV), 2, GCM_VERTEX_DATA_TYPE_F32, GCM_LOCATION_CELL);
                rsxBindVertexArrayAttrib(g_ctx, GCM_VERTEX_ATTRIB_TEX0, 0, off + 8,  sizeof(PV), 2, GCM_VERTEX_DATA_TYPE_F32, GCM_LOCATION_CELL);
                rsxBindVertexArrayAttrib(g_ctx, GCM_VERTEX_ATTRIB_TEX1, 0, off + 16, sizeof(PV), 2, GCM_VERTEX_DATA_TYPE_F32, GCM_LOCATION_CELL);
                rsxBindVertexArrayAttrib(g_ctx, GCM_VERTEX_ATTRIB_TEX2, 0, off + 24, sizeof(PV), 2, GCM_VERTEX_DATA_TYPE_F32, GCM_LOCATION_CELL);
                rsxBindVertexArrayAttrib(g_ctx, GCM_VERTEX_ATTRIB_TEX3, 0, off + 32, sizeof(PV), 4, GCM_VERTEX_DATA_TYPE_F32, GCM_LOCATION_CELL);
                rsxBindVertexArrayAttrib(g_ctx, GCM_VERTEX_ATTRIB_TEX4, 0, off + 48, sizeof(PV), 4, GCM_VERTEX_DATA_TYPE_F32, GCM_LOCATION_CELL);
                rsxBindVertexArrayAttrib(g_ctx, GCM_VERTEX_ATTRIB_TEX5, 0, off + 64, sizeof(PV), 4, GCM_VERTEX_DATA_TYPE_F32, GCM_LOCATION_CELL);
                rsxDrawVertexArray(g_ctx, GCM_TYPE_QUADS, 0, 4);
                rsxBindVertexArrayAttrib(g_ctx, GCM_VERTEX_ATTRIB_TEX1, 0, 0, 0, 0, GCM_VERTEX_DATA_TYPE_F32, GCM_LOCATION_RSX);
                rsxBindVertexArrayAttrib(g_ctx, GCM_VERTEX_ATTRIB_TEX2, 0, 0, 0, 0, GCM_VERTEX_DATA_TYPE_F32, GCM_LOCATION_RSX);
                rsxBindVertexArrayAttrib(g_ctx, GCM_VERTEX_ATTRIB_TEX3, 0, 0, 0, 0, GCM_VERTEX_DATA_TYPE_F32, GCM_LOCATION_RSX);
                rsxBindVertexArrayAttrib(g_ctx, GCM_VERTEX_ATTRIB_TEX4, 0, 0, 0, 0, GCM_VERTEX_DATA_TYPE_F32, GCM_LOCATION_RSX);
                rsxBindVertexArrayAttrib(g_ctx, GCM_VERTEX_ATTRIB_TEX5, 0, 0, 0, 0, GCM_VERTEX_DATA_TYPE_F32, GCM_LOCATION_RSX);
            }
            (void)saved_pos;
        } else {
            gcmTransferScale scale;
            memset(&scale, 0, sizeof(scale));
            scale.conversion = GCM_TRANSFER_CONVERSION_TRUNCATE;
            scale.format = GCM_TRANSFER_SCALE_FORMAT_X8R8G8B8;
            scale.operation = GCM_TRANSFER_OPERATION_SRCCOPY;
            scale.clipX = out_x; scale.clipY = out_y; scale.clipW = (u16)out_w; scale.clipH = (u16)out_h;
            scale.outX = out_x; scale.outY = out_y; scale.outW = (u16)out_w; scale.outH = (u16)out_h;
            scale.ratioX = fix_12_20((float)rt_w / (float)out_w);
            scale.ratioY = fix_12_20((float)rt_h / (float)out_h);
            scale.inW = (u16)rt_w; scale.inH = (u16)rt_h; scale.pitch = (u16)rt_pitch;
            scale.origin = GCM_TRANSFER_ORIGIN_CORNER;
            scale.interp = GCM_TRANSFER_INTERPOLATOR_LINEAR;
            scale.offset = g_rt_color_off;
            gcmTransferSurface surf;
            memset(&surf, 0, sizeof(surf));
            surf.format = GCM_TRANSFER_SURFACE_FORMAT_A8R8G8B8;
            surf.pitch = (u16)g_disp_pitch;
            surf.offset = g_disp_off[g_cur_fb];
            rsxSetTransferScaleSurface(g_ctx, &scale, &surf);
        }
    }

    // 2. Blit crisp Quick Menu centered onto display buffer (no depth buffer / shader needed!)
    build_quick_menu_buf(g_menu_cpu, MENU_W, MENU_H);
    memcpy(g_menu_vram, g_menu_cpu, MENU_W * 4 * MENU_H);
    const int mscale = (g_disp_h >= 1000) ? 3 : 2;
    const u16 mw = (u16)(MENU_W * mscale);
    const u16 mh = (u16)(MENU_H * mscale);
    const int16_t mx = (int16_t)((g_disp_w - mw) / 2u);
    const int16_t my = (int16_t)((g_disp_h - mh) / 2u);
    gcmTransferScale ms;
    memset(&ms, 0, sizeof(ms));
    ms.conversion = GCM_TRANSFER_CONVERSION_TRUNCATE;
    ms.format = GCM_TRANSFER_SCALE_FORMAT_X8R8G8B8;
    ms.operation = GCM_TRANSFER_OPERATION_SRCCOPY;
    ms.clipX = mx; ms.clipY = my; ms.clipW = mw; ms.clipH = mh;
    ms.outX = mx; ms.outY = my; ms.outW = mw; ms.outH = mh;
    ms.ratioX = fix_12_20((float)MENU_W / (float)mw);
    ms.ratioY = fix_12_20((float)MENU_H / (float)mh);
    ms.inW = MENU_W; ms.inH = MENU_H; ms.pitch = MENU_W * 4;
    ms.origin = GCM_TRANSFER_ORIGIN_CORNER;
    ms.interp = GCM_TRANSFER_INTERPOLATOR_NEAREST;
    ms.offset = g_menu_off;
    gcmTransferSurface msurf;
    memset(&msurf, 0, sizeof(msurf));
    msurf.format = GCM_TRANSFER_SURFACE_FORMAT_A8R8G8B8;
    msurf.pitch = (u16)g_disp_pitch;
    msurf.offset = g_disp_off[g_cur_fb];
    rsxSetTransferScaleSurface(g_ctx, &ms, &msurf);

    flip_fb(g_cur_fb);
    g_cur_fb ^= 1u;
#endif
}

// ---- BYOG / Startup Status Screen (480x270 scaled cleanly to display) ----
#ifdef __lv2ppu__
static constexpr int STAT_W = 480;
static constexpr int STAT_H = 270;
static uint32_t* g_stat_vram = nullptr;
static uint32_t  g_stat_off = 0;
static uint32_t* g_stat_cpu = nullptr;
#endif

void ps3_rsx_release_status_buf(void) {
#ifdef __lv2ppu__
    if (g_stat_vram) { wait_rsx_idle_timeout("stat_free"); rsxFree(g_stat_vram); g_stat_vram = nullptr; g_stat_off = 0; }
    if (g_stat_cpu)  { free(g_stat_cpu); g_stat_cpu = nullptr; }
    g_disp_clear_cnt = 2;
#endif
}

void ps3_rsx_show_status_screen(const char* title, const char* const* lines, int nlines, int progress_pct, uint32_t accent_color) {
#ifdef __lv2ppu__
    if (!g_ready) return;
    if (!g_stat_vram) {
        g_stat_vram = (uint32_t*)rsxMemalign(64, STAT_W * 4 * STAT_H);
        if (g_stat_vram) rsxAddressToOffset(g_stat_vram, &g_stat_off);
    }
    if (!g_stat_cpu) {
        g_stat_cpu = (uint32_t*)memalign(128, STAT_W * 4 * STAT_H);
    }
    if (!g_stat_vram || !g_stat_cpu) return;

    // Background + slate card + gold/accent border
    draw_rect_buf(g_stat_cpu, STAT_W, STAT_H, 0, 0, STAT_W, STAT_H, 0xFF070B12u);
    draw_rect_buf(g_stat_cpu, STAT_W, STAT_H, 24, 24, STAT_W - 24, STAT_H - 24, accent_color);
    draw_rect_buf(g_stat_cpu, STAT_W, STAT_H, 26, 26, STAT_W - 26, STAT_H - 26, 0xFF101622u);
    draw_rect_buf(g_stat_cpu, STAT_W, STAT_H, 26, 26, STAT_W - 26, 54, 0xFF1F2D48u);
    draw_rect_buf(g_stat_cpu, STAT_W, STAT_H, 26, 54, STAT_W - 26, 55, accent_color);
    if (title) draw_text_buf(g_stat_cpu, STAT_W, STAT_H, 40, 37, title, 0xFFFFD866u);

    for (int i = 0; i < nlines && i < 8; i++) {
        if (lines[i] && lines[i][0]) {
            draw_text_buf(g_stat_cpu, STAT_W, STAT_H, 40, 72 + i * 20, lines[i],
                          (i == 0) ? 0xFFFFFFFFu : 0xFFC0D0E8u);
        }
    }

    if (progress_pct >= 0) {
        if (progress_pct > 100) progress_pct = 100;
        const int bx0 = 40, bx1 = STAT_W - 40, by0 = 198, by1 = 220;
        draw_rect_buf(g_stat_cpu, STAT_W, STAT_H, bx0, by0, bx1, by1, 0xFF3A4A66u);
        draw_rect_buf(g_stat_cpu, STAT_W, STAT_H, bx0 + 2, by0 + 2, bx1 - 2, by1 - 2, 0xFF0A0F18u);
        const int fill_w = ((bx1 - bx0 - 4) * progress_pct) / 100;
        if (fill_w > 0) {
            draw_rect_buf(g_stat_cpu, STAT_W, STAT_H, bx0 + 2, by0 + 2, bx0 + 2 + fill_w, by1 - 2, accent_color);
        }
        char pbuf[16];
        snprintf(pbuf, sizeof(pbuf), "%3d%%", progress_pct);
        draw_text_buf(g_stat_cpu, STAT_W, STAT_H, (STAT_W - 24) / 2, by1 + 6, pbuf, 0xFFFFFFFFu);
    }

    if (!g_first_fb) wait_flip();
    else g_first_fb = false;
    memcpy(g_stat_vram, g_stat_cpu, STAT_W * 4 * STAT_H);

    gcmTransferScale sc;
    memset(&sc, 0, sizeof(sc));
    sc.conversion = GCM_TRANSFER_CONVERSION_TRUNCATE;
    sc.format = GCM_TRANSFER_SCALE_FORMAT_X8R8G8B8;
    sc.operation = GCM_TRANSFER_OPERATION_SRCCOPY;
    sc.clipX = 0; sc.clipY = 0; sc.clipW = (u16)g_disp_w; sc.clipH = (u16)g_disp_h;
    sc.outX = 0; sc.outY = 0; sc.outW = (u16)g_disp_w; sc.outH = (u16)g_disp_h;
    sc.ratioX = fix_12_20((float)STAT_W / (float)g_disp_w);
    sc.ratioY = fix_12_20((float)STAT_H / (float)g_disp_h);
    sc.inW = STAT_W; sc.inH = STAT_H; sc.pitch = STAT_W * 4;
    sc.origin = GCM_TRANSFER_ORIGIN_CORNER;
    sc.interp = GCM_TRANSFER_INTERPOLATOR_NEAREST;
    sc.offset = g_stat_off;
    gcmTransferSurface surf;
    memset(&surf, 0, sizeof(surf));
    surf.format = GCM_TRANSFER_SURFACE_FORMAT_A8R8G8B8;
    surf.pitch = (u16)g_disp_pitch;
    surf.offset = g_disp_off[g_cur_fb];
    rsxSetTransferScaleSurface(g_ctx, &sc, &surf);

    flip_fb(g_cur_fb);
    g_cur_fb ^= 1u;
#else
    (void)title; (void)lines; (void)nlines; (void)progress_pct; (void)accent_color;
#endif
}

} // extern "C"
