#pragma once
#include <stdint.h>

#ifdef __cplusplus
extern "C" {
#endif

// ---- Core RSX lifecycle & present ----
bool ps3_rsx_init(void);
void ps3_rsx_shutdown(void);
bool ps3_rsx_is_ready(void);
void ps3_rsx_resolution(uint32_t* out_w, uint32_t* out_h);

// ---- Debug overlay ----
void ps3_rsx_toggle_overlay(void);
bool ps3_rsx_overlay_enabled(void);
void ps3_rsx_set_overlay_stats(double fps, double frame_ms, uint32_t emu_frame, uint64_t ticks,
                               uint64_t sc_hit, uint64_t sc_miss,
                               uint64_t sp_hit, uint64_t sp_miss,
                               uint64_t cr_hit, uint64_t cr_miss);

// Legacy CPU-framebuffer present (fallback when PS3_RSX_GPU_RASTER == 0)
void ps3_rsx_present(const uint32_t* rgb512x448, int w, int h);

// ---- Hardware RSX GPU Rasterizer (PS3_RSX_GPU_RASTER == 1) ----
// Upload flat ROMs straight into RSX 256 MB GDDR3 VRAM (frees 48 MB XDR RAM!)
bool ps3_rsx_upload_vram_roms(const char* sams_dir);

// 3D hardware command submission (called from video3d.cpp instead of software rasterizer)
struct Ps3Rsx3dVert {
    float x, y, z, w;   // buffer coords (0..512, 0..512, 0..1, clip w > 0)
    float s, t;         // un-divided texture coords (0..1 per 1024 texels)
    float light;        // 0..255
};

struct Ps3Rsx3dTri {
    Ps3Rsx3dVert v[3];
    uint8_t flat, tex4bpp, texIndex, blend;
    uint16_t texPageSmall, colorIndex;
    uint32_t palOffset;
    uint16_t texscrollx, texscrolly, tex_mask_x, tex_mask_y;
    int16_t clip_l, clip_t, clip_r, clip_b;
};

void ps3_rsx_3d_clear(void);
void ps3_rsx_3d_push_tri(const Ps3Rsx3dTri& tri);
uint32_t ps3_rsx_3d_tri_count(void);

// 2D hardware sprite tile quad (16x16 tile in sprtile.bin VRAM atlas)
struct Ps3RsxSpriteQuad {
    float x0, y0, x1, y1;   // screen coords (512x448 space)
    float u0, v0, u1, v1;   // tile UV (0..1, flipped if xflip/yflip)
    float z;                // 0..1 (smaller = nearer)
    float code;             // tile element index in g_gfx[4|5]
    float colorBase;        // palette base (0..4095)
    uint8_t is4bpp;
    uint8_t blend;          // 0=opaque, 1=blend
    uint8_t prio;           // 0..7 priority band
    uint8_t pad;
};

// 2D tilemap layer descriptor (matches video.cpp tilemap_draw_roz_core_line)
struct Ps3RsxTileLayer {
    const uint32_t* vram;   // 128x128 or 256x64 words (m_videoram + (tm << 14))
    const uint32_t* roz;    // 448 * 4 uint32 words: [startx, starty, incxx, incxy] (16.16 signed)
    int tm;                 // 0..3
    int tm_w, tm_h;         // e.g. 1024x1024, 2048x2048, 4096x1024
    int cols;               // 128 or 256
    int tile_size;          // 8 or 16
    int bpp8;               // 0 or 1
    int wrap;               // 0 or 1
    int clut_row;           // 0=pal_main, 1=pal_fade0, 2=pal_fade1
    int mosaic;             // 0..15
    int blend_mode;         // 1=opaque, 2=additive, 3=50% alpha
    int remap_on;
    uint32_t remap_mask, remap_or;
    int num_elements;
    int granularity, num_colors;
};

// Execute complete hardware RSX frame: palettes + 3D + back 2D/spr + 3D composite + front 2D/spr + overlay + flip!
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
    const uint8_t* layer_prio,        // [4] priority 0..31
    const uint8_t* layer_enabled,     // [4] 0 or 1
    const Ps3RsxTileLayer* layers,    // [4]
    const Ps3RsxSpriteQuad* sprites,
    uint32_t sprite_count,
    bool sprite_zsort,
    bool sprite_blend_half            // tcram 0x4c bit 16
);

// Helper timing report (ms spent on CPU recording/submitting RSX frame)
void ps3_rsx_prof_take(double* gpu_submit_ms, double* pal_ms, double* tm_ms, double* spr_ms, double* d3_ms, uint32_t* tris, uint32_t* sprs);

#ifdef __cplusplus
}
#endif
