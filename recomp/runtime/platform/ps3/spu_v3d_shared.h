#pragma once
#include <stdint.h>

// Shared 128-byte aligned PPU <-> Cell SPU 2 (SPE 2) async 3D geometry pipeline.
// PPU 0 enqueues tiny 592-byte display-list jobs and immediately resumes MIPS R4300i;
// SPE 2 streams m_vertsrom (24 MB) via 16 KB MFC DMA bursts, transforms/culls/lights/clips
// all polygons, and DMAs exact 112-byte triangles directly into XDR RAM for RSX vblank draw!

#define SPU_V3D_MAX_TRIS   8192u
#define SPU_V3D_JOB_QUEUE  64u

#define SPU_V3D_JOB_NONE   0u
#define SPU_V3D_JOB_DL     1u
#define SPU_V3D_JOB_CLEAR  2u
#define SPU_V3D_JOB_QUIT   3u

struct SpuV3dVert {
    float x, y, z, w;
    float s, t, light;
};

// Exact layout match with Ps3Rsx3dTri (112 bytes, multiple of 16 bytes for direct MFC DMA!).
struct __attribute__((aligned(16))) SpuV3dTri {
    SpuV3dVert v[3];                                    // 84 bytes (0x00..0x53)
    uint8_t  flat, tex4bpp, texIndex, blend;            //  4 bytes (0x54..0x57)
    uint16_t texPageSmall, colorIndex;                  //  4 bytes (0x58..0x5B)
    uint32_t palOffset;                                 //  4 bytes (0x5C..0x5F)
    uint16_t texscrollx, texscrolly, tex_mask_x, tex_mask_y; // 8 bytes (0x60..0x67)
    int16_t  clip_l, clip_t, clip_r, clip_b;            //  8 bytes (0x68..0x6F)
};

// 592 bytes (multiple of 16 bytes for clean MFC DMA)
struct __attribute__((aligned(16))) SpuV3dJob {
    uint32_t kind;              // 0x00: SPU_V3D_JOB_*
    uint32_t dl_upload;         // 0x04: m_dl_upload register value
    uint32_t pad[2];            // 0x08..0x0F
    uint16_t wrap_mask[32];     // 0x10..0x4F: hoisted 16*2 texture wrap masks
    uint16_t dl[256];           // 0x50..0x24F: 16 packets x 16 u16 display list
};

// PPU-owned 128-byte cache line (read-only on SPU — SPU NEVER writes this back!)
struct __attribute__((aligned(128))) SpuV3dCtl {
    uint64_t vertsrom_ea;       // 0x00: 128-byte aligned EA of 24 MB vertsrom.bin
    uint32_t vertsrom_words;    // 0x08: number of u16 words (0xC00000)
    uint32_t pad0;              // 0x0C
    uint64_t tris_out_ea;       // 0x10: 128-byte aligned EA of SpuV3dTri[SPU_V3D_MAX_TRIS]
    uint32_t head;              // 0x18: PPU-written monotonic job enqueue counter
    uint32_t pad1;              // 0x1C
    uint8_t  pad2[96];          // 0x20..0x7F
};

// SPU-owned 128-byte cache line (read-only on PPU after init — prevents head/tail DMA clobber!)
struct __attribute__((aligned(128))) SpuV3dStatus {
    uint32_t tail;              // 0x00: SPU-written monotonic job completed counter
    uint32_t tri_count;         // 0x04: SPU-written live triangle count (fenced with tail)
    uint32_t spu_dec_ticks;     // 0x08: Cell SPU decrementer ticks (79.8 MHz) accumulated
    uint32_t spu_jobs_done;     // 0x0C: debug counter
    uint32_t bad_geom;          // 0x10: debug counter
    uint8_t  pad[108];          // 0x14..0x7F
};

// Shared XDR job ring lives separately (aligned 128 B) so header stays 128 B.
struct __attribute__((aligned(128))) SpuV3dRing {
    SpuV3dJob jobs[SPU_V3D_JOB_QUEUE];
};
