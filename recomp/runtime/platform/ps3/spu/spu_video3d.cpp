// Cell SPU 2 (SPE 2) autonomous async 3D geometry worker for HNG64.
// Streams 24 MB vertsrom.bin via 16 KB MFC DMA bursts, performs matrix transform,
// backface culling, lighting, W-plane clipping, projection, and DMAs 112-byte triangles
// straight into XDR RAM for RSX GPU rendering at vblank.
#include <spu_intrinsics.h>
#include <spu_mfcio.h>
#include <sys/spu_thread.h>
#include <stdint.h>
#include <string.h>
#include <math.h>

#include "../spu_v3d_shared.h"

static constexpr uint32_t TAG_CTL = 0;
static constexpr uint32_t TAG_VRM = 1;
static constexpr uint32_t TAG_OUT = 2;

static constexpr uint32_t VRM_BUF_BYTES = 16384u;
static constexpr uint32_t VRM_BUF_WORDS = VRM_BUF_BYTES / 2u;
static constexpr uint32_t OUT_BATCH_MAX = 64u; // 64 * 112 = 7168 bytes (<= 16 KB MFC DMA)

static SpuV3dCtl    g_ctl    __attribute__((aligned(128)));
static SpuV3dStatus g_status __attribute__((aligned(128)));
static SpuV3dJob    g_job    __attribute__((aligned(128)));
static uint8_t   g_hdr_buf[128] __attribute__((aligned(128)));
static uint16_t  g_vrm_buf[VRM_BUF_WORDS] __attribute__((aligned(128)));
static SpuV3dTri g_out_buf[OUT_BATCH_MAX] __attribute__((aligned(128)));

static uint64_t g_vertsrom_ea = 0;
static uint32_t g_vertsrom_words = 0;
static uint64_t g_tris_out_ea = 0;
static uint32_t g_tri_count = 0;
static uint32_t g_out_count = 0;
static uint32_t g_bad_geom = 0;

// 3D state matching video3d.cpp exactly
static uint16_t m_texturescrollx = 0, m_texturescrolly = 0, m_paletteState3d = 0;
static uint16_t m_modelscalex = 0, m_modelscaley = 0, m_modelscalez = 0;
static float m_projectionMatrix[16] = {};
static float m_modelViewMatrix[16] = {};
static float m_cameraMatrix[16] = {};
static float m_lightStrength = 0.0f;
static float m_lightVector[3] = {};
static uint32_t m_dl_upload = 0;
static int g_view_left = 0, g_view_right = 512, g_view_top = 0, g_view_bottom = 512;
static float g_view_offx = 0.0f, g_view_offy = 0.0f;

static inline void dma_get_wait(void* ls, uint64_t ea, uint32_t bytes, uint32_t tag) {
    mfc_get(ls, ea, bytes, tag, 0, 0);
    mfc_write_tag_mask(1u << tag);
    mfc_read_tag_status_all();
}

static inline void dma_putf_wait(void* ls, uint64_t ea, uint32_t bytes, uint32_t tag) {
    mfc_putf(ls, ea, bytes, tag, 0, 0);
    mfc_write_tag_mask(1u << tag);
    mfc_read_tag_status_all();
}

static inline void flush_out_tris() {
    if (g_out_count == 0) return;
    const uint32_t bytes = g_out_count * (uint32_t)sizeof(SpuV3dTri);
    const uint64_t ea = g_tris_out_ea + (uint64_t)g_tri_count * sizeof(SpuV3dTri);
    // Double-check alignment: g_tris_out_ea is 128-byte aligned, sizeof(SpuV3dTri) == 112 (divisible by 16!)
    mfc_put(g_out_buf, ea, bytes, TAG_OUT, 0, 0);
    mfc_write_tag_mask(1u << TAG_OUT);
    mfc_read_tag_status_all();
    g_tri_count += g_out_count;
    g_out_count = 0;
}

static inline SpuV3dTri* alloc_out_tri() {
    if (g_tri_count + g_out_count >= SPU_V3D_MAX_TRIS) return nullptr;
    if (g_out_count >= OUT_BATCH_MAX) flush_out_tris();
    return &g_out_buf[g_out_count++];
}

// Streaming DMA cursor over 24 MB vertsrom.bin
struct VromStream {
    uint32_t buf_start_word;
    uint32_t buf_valid_words;
    uint32_t cur_word;

    void load_at(uint32_t word_idx) {
        if (word_idx >= g_vertsrom_words) { buf_start_word = 0; buf_valid_words = 0; cur_word = word_idx; return; }
        // Align down to 8 words (16 bytes) for MFC DMA
        const uint32_t aligned_word = word_idx & ~7u;
        uint32_t avail = g_vertsrom_words - aligned_word;
        if (avail > VRM_BUF_WORDS) avail = VRM_BUF_WORDS;
        const uint32_t bytes = (avail * 2u) & ~15u;
        if (bytes == 0) { buf_start_word = 0; buf_valid_words = 0; cur_word = word_idx; return; }
        dma_get_wait(g_vrm_buf, g_vertsrom_ea + (uint64_t)aligned_word * 2u, bytes, TAG_VRM);
        buf_start_word = aligned_word;
        buf_valid_words = bytes / 2u;
        cur_word = word_idx;
    }

    inline const uint16_t* ensure(uint32_t need_words) {
        if (cur_word + need_words > g_vertsrom_words) return nullptr;
        if (cur_word < buf_start_word || (cur_word + need_words) > (buf_start_word + buf_valid_words)) {
            load_at(cur_word);
            if (cur_word + need_words > buf_start_word + buf_valid_words) return nullptr;
        }
        return &g_vrm_buf[cur_word - buf_start_word];
    }
};

static inline void setIdentity(float* m) {
    for (int i = 0; i < 16; i++) m[i] = 0.0f;
    m[0] = m[5] = m[10] = m[15] = 1.0f;
}

static inline float uToF(uint16_t input) {
    return float((int16_t)input) * (1.0f / 32768.0f);
}

static void matmul4(float* product, const float* a, const float* b) {
    float tmp[16];
    for (int i = 0; i < 4; i++) {
        const float ai0 = a[0 + i], ai1 = a[4 + i], ai2 = a[8 + i], ai3 = a[12 + i];
        tmp[0 + i]  = ai0 * b[0]  + ai1 * b[1]  + ai2 * b[2]  + ai3 * b[3];
        tmp[4 + i]  = ai0 * b[4]  + ai1 * b[5]  + ai2 * b[6]  + ai3 * b[7];
        tmp[8 + i]  = ai0 * b[8]  + ai1 * b[9]  + ai2 * b[10] + ai3 * b[11];
        tmp[12 + i] = ai0 * b[12] + ai1 * b[13] + ai2 * b[14] + ai3 * b[15];
    }
    memcpy(product, tmp, sizeof(tmp));
}

struct PolyVert {
    float wc[3];
    float uv[2];
    float nrm[3];
    float light;
};

struct ClipVert {
    float x, y, z, w;
    float s, t, light;
};

static int frustum_clip_w(const ClipVert* v, int n, ClipVert* out) {
    if (n <= 0) return 0;
    const float W_PLANE = 0.000001f;
    ClipVert clipv[10];
    int cv = 0;
    int previ = n - 1;
    for (int i = 0; i < n; i++) {
        const int s1 = (v[i].w < W_PLANE) ? -1 : 1;
        const int s2 = (v[previ].w < W_PLANE) ? -1 : 1;
        if (s1 * s2 < 0) {
            const float wdiv = v[previ].w - v[i].w;
            if (wdiv == 0.0f) return 0;
            const float t = fabsf((W_PLANE - v[previ].w) / wdiv);
            ClipVert& c = clipv[cv++];
            c.x = v[previ].x + (v[i].x - v[previ].x) * t;
            c.y = v[previ].y + (v[i].y - v[previ].y) * t;
            c.z = v[previ].z + (v[i].z - v[previ].z) * t;
            c.w = v[previ].w + (v[i].w - v[previ].w) * t;
            c.s = v[previ].s + (v[i].s - v[previ].s) * t;
            c.t = v[previ].t + (v[i].t - v[previ].t) * t;
            c.light = v[previ].light + (v[i].light - v[previ].light) * t;
            if (cv >= 10) break;
        }
        if (s1 > 0 && cv < 10) clipv[cv++] = v[i];
        previ = i;
    }
    memcpy(out, clipv, sizeof(ClipVert) * (uint32_t)cv);
    return cv;
}

static inline void reset_3d_state() {
    g_tri_count = 0;
    g_out_count = 0;
    m_paletteState3d = 0;
    setIdentity(m_projectionMatrix);
    setIdentity(m_modelViewMatrix);
    setIdentity(m_cameraMatrix);
    g_view_left = 0; g_view_right = 512; g_view_top = 0; g_view_bottom = 512;
    g_view_offx = g_view_offy = 0.0f;
}

static void setCameraTransformation(const uint16_t* p) {
    m_cameraMatrix[0]  = uToF(p[1]);  m_cameraMatrix[4]  = uToF(p[2]);  m_cameraMatrix[8]  = uToF(p[3]);  m_cameraMatrix[3]  = 0.0f;
    m_cameraMatrix[1]  = uToF(p[4]);  m_cameraMatrix[5]  = uToF(p[5]);  m_cameraMatrix[9]  = uToF(p[6]);  m_cameraMatrix[7]  = 0.0f;
    m_cameraMatrix[2]  = uToF(p[7]);  m_cameraMatrix[6]  = uToF(p[8]);  m_cameraMatrix[10] = uToF(p[9]);  m_cameraMatrix[11] = 0.0f;
    m_cameraMatrix[12] = uToF(p[10]); m_cameraMatrix[13] = uToF(p[11]); m_cameraMatrix[14] = uToF(p[12]); m_cameraMatrix[15] = 1.0f;
}

static void setLighting(const uint16_t* p) {
    m_lightVector[0] = uToF(p[3]);
    m_lightVector[1] = uToF(p[4]);
    m_lightVector[2] = uToF(p[5]);
    m_lightStrength = uToF(p[9]);
}

static void set3dFlags(const uint16_t* p) {
    m_texturescrollx = p[1];
    m_texturescrolly = p[2];
    m_paletteState3d = p[8];
    m_modelscalex = p[5];
    m_modelscaley = p[6];
    m_modelscalez = p[7];
}

static void setCameraProjectionMatrix(const uint16_t* p) {
    const int win_r = (int16_t)p[10], win_l = (int16_t)p[11], win_t = (int16_t)p[12], win_b = (int16_t)p[13];
    const bool full_screen = (win_l == -256 && win_r == 256 && win_t == 224 && win_b == -224);
    const bool sane = (win_r > win_l && win_t > win_b);
    const bool shifted_full = sane && ((win_r - win_l) == 512) && ((win_t - win_b) == 448);
    const bool use_window = sane && !shifted_full;
    if (!full_screen && use_window) {
        const float ky = 512.0f / 448.0f;
        int vl = 256 + win_l; if (vl < 0) vl = 0;
        int vr = 256 + win_r; if (vr > 512) vr = 512;
        int vt = (int)lrintf(256.0f - win_t * ky); if (vt < 0) vt = 0;
        int vb = (int)lrintf(256.0f - win_b * ky); if (vb > 512) vb = 512;
        g_view_left = vl; g_view_right = vr; g_view_top = vt; g_view_bottom = vb;
        g_view_offx = (float)(int16_t)p[1];
        g_view_offy = -(float)(int16_t)p[2] * ky;
    } else {
        g_view_left = 0; g_view_right = 512; g_view_top = 0; g_view_bottom = 512;
        g_view_offx = g_view_offy = 0.0f;
    }
    const float left   = use_window ? uToF(0xFF00) : uToF(p[11]);
    const float right  = use_window ? uToF(0x0100) : uToF(p[10]);
    const float top    = use_window ? uToF(0x00E0) : uToF(p[12]);
    const float bottom = use_window ? uToF(0xFF20) : uToF(p[13]);
    const float screenZ = uToF(p[6]) * uToF(p[4]) + uToF(p[6]);
    const float near_   = uToF(p[5]) * uToF(p[4]) + uToF(p[5]);
    const float far_    = -(screenZ * near_) / (screenZ - 2.0f * near_);
    float* m = m_projectionMatrix;
    m[0]  = (2.0f * screenZ) / (right - left); m[1]  = 0.0f; m[2] = 0.0f; m[3] = 0.0f;
    m[4]  = 0.0f; m[5] = (2.0f * screenZ) / (top - bottom); m[6] = 0.0f; m[7] = 0.0f;
    m[8]  = (right + left) / (right - left);   m[9]  = (top + bottom) / (top - bottom);
    m[10] = -((far_ + near_) / (far_ - near_)); m[11] = -1.0f;
    m[12] = 0.0f; m[13] = 0.0f; m[14] = -((2.0f * far_ * near_) / (far_ - near_)); m[15] = 0.0f;
}

static inline void recover_std_vert(PolyVert& pv, uint16_t& color_idx, bool flat, bool use_scale,
                                    const uint16_t* cv, int& ctr) {
    float wx = uToF(cv[ctr++]);
    float wy = uToF(cv[ctr++]);
    float wz = uToF(cv[ctr++]);
    ctr++; // maybe_blend
    pv.uv[0] = uToF(cv[ctr]);
    if (flat) color_idx = cv[ctr] >> 5;
    ctr++;
    pv.uv[1] = uToF(cv[ctr++]);
    if (use_scale) {
        wx = (wx * m_modelscalez) * (1.0f / 256.0f);
        wy = (wy * m_modelscaley) * (1.0f / 256.0f);
        wz = (wz * m_modelscalex) * (1.0f / 256.0f);
    }
    pv.wc[0] = wx; pv.wc[1] = wy; pv.wc[2] = wz;
}

static void recoverPolygonBlock(const uint16_t* packet, const uint16_t* wrap_mask) {
    float objectMatrix[16];
    setIdentity(objectMatrix);
    objectMatrix[8]  = uToF(packet[7]);  objectMatrix[4]  = uToF(packet[8]);  objectMatrix[0]  = uToF(packet[9]);  objectMatrix[3]  = 0.0f;
    objectMatrix[9]  = uToF(packet[10]); objectMatrix[5]  = uToF(packet[11]); objectMatrix[1]  = uToF(packet[12]); objectMatrix[7]  = 0.0f;
    objectMatrix[10] = uToF(packet[13]); objectMatrix[6]  = uToF(packet[14]); objectMatrix[2]  = uToF(packet[15]); objectMatrix[11] = 0.0f;
    objectMatrix[12] = uToF(packet[4]);  objectMatrix[13] = uToF(packet[5]);  objectMatrix[14] = uToF(packet[6]);  objectMatrix[15] = 1.0f;

    setIdentity(m_modelViewMatrix);
    if ((m_dl_upload >> 10) & 1) matmul4(m_modelViewMatrix, m_modelViewMatrix, m_cameraMatrix);
    matmul4(m_modelViewMatrix, m_modelViewMatrix, objectMatrix);
    float mvp[16];
    matmul4(mvp, m_projectionMatrix, m_modelViewMatrix);

    const bool do_light = (packet[1] & 0x0008) && (m_lightStrength > 0.0f);
    if (do_light) {
        const float lv_len2 = m_lightVector[0] * m_lightVector[0] + m_lightVector[1] * m_lightVector[1] + m_lightVector[2] * m_lightVector[2];
        if (lv_len2 > 1e-12f) {
            const float inv = 1.0f / sqrtf(lv_len2);
            m_lightVector[0] *= inv; m_lightVector[1] *= inv; m_lightVector[2] *= inv;
        }
    }
    const bool do_cull = (packet[1] & 0x0010) != 0;
    const bool use_scale = (packet[1] & 0x0040) != 0;
    const bool use_texscroll = (packet[1] & 0x0080) != 0;
    const bool use_palstate = (packet[1] & 0x0100) != 0;
    const uint32_t palstate_or = ((m_paletteState3d >> 8) & 0x3fu) * 0x80u;
    const float light_scale = m_lightStrength * 16384.0f;
    const float lv0 = m_lightVector[0], lv1 = m_lightVector[1], lv2 = m_lightVector[2];

    const uint32_t threeDOffset = ((uint32_t)packet[2] << 16) | (uint32_t)packet[3];
    if ((uint64_t)threeDOffset * 3u + 21u > g_vertsrom_words) { g_bad_geom++; return; }

    // Fetch 22-byte header (aligned 64 B, safely clamped to ROM end)
    const uint32_t hdr_word = threeDOffset * 3u;
    const uint32_t hdr_aligned = hdr_word & ~7u;
    uint32_t hdr_bytes = (g_vertsrom_words - hdr_aligned) * 2u;
    if (hdr_bytes > 64u) hdr_bytes = 64u;
    hdr_bytes &= ~15u;
    if (hdr_bytes < 32u) { g_bad_geom++; return; }
    const uint64_t hdr_ea = g_vertsrom_ea + (uint64_t)hdr_aligned * 2u;
    dma_get_wait(g_hdr_buf, hdr_ea, hdr_bytes, TAG_VRM);
    const uint16_t* tp = ((const uint16_t*)g_hdr_buf) + (hdr_word - hdr_aligned);

    uint32_t address[4], size[4];
    address[0] = tp[0]; address[1] = tp[1];
    const uint32_t megaOffset = tp[2];
    address[2] = tp[3]; address[3] = tp[4];
    size[0] = tp[6]; size[1] = tp[7];
    size[2] = tp[9]; size[3] = tp[10];
    for (int k = 0; k < 4; k++) address[k] |= (megaOffset << 16);

    VromStream stream;
    PolyVert vert[3] = {};
    PolyVert prev_v0 = {}, prev_v2 = {};
    float faceN[3] = {}, prev_fn[3] = {};
    uint32_t numPolys = 0;

    for (int k = 0; k < 4; k++) {
        if ((uint64_t)address[k] * 3u >= g_vertsrom_words) { g_bad_geom++; continue; }
        stream.cur_word = address[k] * 3u;
        stream.buf_start_word = 0;
        stream.buf_valid_words = 0;

        for (uint32_t l = 0; l < size[k]; l++) {
            const uint16_t* co = stream.ensure(40u);
            if (!co) { g_bad_geom++; break; }
            if (numPolys >= 10000u) return;
            const uint8_t chunkType = (uint8_t)(co[0] & 0x00ffu);
            if (co[0] & 0xff00u) continue;

            const uint16_t c1 = co[1];
            const uint8_t tex4bpp = (c1 & 0x1000u) ? 1u : 0u;
            const uint16_t texPageSmall = co[2];
            const uint8_t texIndex = (uint8_t)(c1 & 0x000fu);
            const uint16_t mask_x = wrap_mask[texIndex * 2u + 0u];
            const uint16_t mask_y = wrap_mask[texIndex * 2u + 1u];
            const bool flat = !(c1 & 0x8000u);
            const bool blend = (c1 & 0x4000u) != 0;
            uint32_t palOffset = (uint32_t)((c1 & 0x0ff0u) >> 4) << 3;
            if (use_palstate) palOffset |= palstate_or;
            const uint16_t tsx = use_texscroll ? m_texturescrollx : 0u;
            const uint16_t tsy = use_texscroll ? m_texturescrolly : 0u;
            uint16_t colorIndex = 0;
            bool shared_normal = false;
            int ctr = 3;

            switch (chunkType) {
            case 0x05: case 0x0f:
                for (int m = 0; m < 3; m++) {
                    recover_std_vert(vert[m], colorIndex, flat, use_scale, co, ctr);
                    vert[m].nrm[0] = uToF(co[ctr++]);
                    vert[m].nrm[1] = uToF(co[ctr++]);
                    vert[m].nrm[2] = uToF(co[ctr++]);
                }
                faceN[0] = uToF(co[ctr++]);
                faceN[1] = uToF(co[ctr++]);
                faceN[2] = uToF(co[ctr++]);
                break;
            case 0x04: case 0x0e: case 0x24: case 0x2e:
                for (int m = 0; m < 3; m++) recover_std_vert(vert[m], colorIndex, flat, use_scale, co, ctr);
                for (int c = 0; c < 3; c++) {
                    const float n = uToF(co[ctr++]);
                    vert[0].nrm[c] = vert[1].nrm[c] = vert[2].nrm[c] = n;
                    faceN[c] = n;
                }
                shared_normal = true;
                break;
            case 0x87: case 0x97: case 0xd7: case 0xc7:
                vert[1] = prev_v0;
                vert[2] = prev_v2;
                recover_std_vert(vert[0], colorIndex, flat, use_scale, co, ctr);
                vert[0].nrm[0] = uToF(co[ctr++]);
                vert[0].nrm[1] = uToF(co[ctr++]);
                vert[0].nrm[2] = uToF(co[ctr++]);
                faceN[0] = uToF(co[ctr++]);
                faceN[1] = uToF(co[ctr++]);
                faceN[2] = uToF(co[ctr++]);
                break;
            case 0x86: case 0x96: case 0xb6: case 0xc6: case 0xd6:
                vert[1] = prev_v0;
                vert[2] = prev_v2;
                recover_std_vert(vert[0], colorIndex, flat, use_scale, co, ctr);
                vert[0].nrm[0] = faceN[0] = prev_fn[0];
                vert[0].nrm[1] = faceN[1] = prev_fn[1];
                vert[0].nrm[2] = faceN[2] = prev_fn[2];
                ctr += 3;
                break;
            default:
                break;
            }

            stream.cur_word += (uint32_t)ctr;
            numPolys++;

            prev_v0 = vert[0];
            prev_v2 = vert[2];
            prev_fn[0] = faceN[0]; prev_fn[1] = faceN[1]; prev_fn[2] = faceN[2];

            // Backface & Z cull BEFORE lighting!
            const float wx0 = vert[0].wc[0], wy0 = vert[0].wc[1], wz0 = vert[0].wc[2];
            const float crz = wx0 * m_modelViewMatrix[2] + wy0 * m_modelViewMatrix[6] + wz0 * m_modelViewMatrix[10] + m_modelViewMatrix[14];
            if (crz > 0.0f) continue;
            if (do_cull) {
                const float crx = wx0 * m_modelViewMatrix[0] + wy0 * m_modelViewMatrix[4] + wz0 * m_modelViewMatrix[8]  + m_modelViewMatrix[12];
                const float cry = wx0 * m_modelViewMatrix[1] + wy0 * m_modelViewMatrix[5] + wz0 * m_modelViewMatrix[9]  + m_modelViewMatrix[13];
                const float cnx = faceN[0] * m_modelViewMatrix[0] + faceN[1] * m_modelViewMatrix[4] + faceN[2] * m_modelViewMatrix[8];
                const float cny = faceN[0] * m_modelViewMatrix[1] + faceN[1] * m_modelViewMatrix[5] + faceN[2] * m_modelViewMatrix[9];
                const float cnz = faceN[0] * m_modelViewMatrix[2] + faceN[1] * m_modelViewMatrix[6] + faceN[2] * m_modelViewMatrix[10];
                if ((crx * cnx + cry * cny + crz * cnz) >= 0.0f) continue;
            }

            if (do_light) {
                const int n_lit = shared_normal ? 1 : 3;
                for (int v = 0; v < n_lit; v++) {
                    const float nx = vert[v].nrm[0], ny = vert[v].nrm[1], nz = vert[v].nrm[2];
                    const float tx = nx * objectMatrix[0] + ny * objectMatrix[4] + nz * objectMatrix[8];
                    const float ty = nx * objectMatrix[1] + ny * objectMatrix[5] + nz * objectMatrix[9];
                    const float tz = nx * objectMatrix[2] + ny * objectMatrix[6] + nz * objectMatrix[10];
                    const float len2 = tx * tx + ty * ty + tz * tz;
                    float intensity = 0.0f;
                    if (len2 > 1e-12f) {
                        const float inv = 1.0f / sqrtf(len2);
                        intensity = -(tx * lv0 + ty * lv1 + tz * lv2) * inv;
                        if (intensity > 0.0f) {
                            intensity *= light_scale;
                            if (intensity >= 255.0f) intensity = 255.0f;
                        } else {
                            intensity = 0.0f;
                        }
                    }
                    vert[v].light = intensity;
                }
                if (shared_normal) vert[1].light = vert[2].light = vert[0].light;
            } else {
                vert[0].light = vert[1].light = vert[2].light = 0.0f;
            }

            float ccx[3], ccy[3], ccz[3], ccw[3];
            bool need_w_clip = false;
            for (int m = 0; m < 3; m++) {
                const float x = vert[m].wc[0], y = vert[m].wc[1], z = vert[m].wc[2];
                ccx[m] = x * mvp[0] + y * mvp[4] + z * mvp[8]  + mvp[12];
                ccy[m] = x * mvp[1] + y * mvp[5] + z * mvp[9]  + mvp[13];
                ccz[m] = x * mvp[2] + y * mvp[6] + z * mvp[10] + mvp[14];
                ccw[m] = x * mvp[3] + y * mvp[7] + z * mvp[11] + mvp[15];
                if (ccw[m] < 0.000001f) need_w_clip = true;
            }

            if (__builtin_expect(!need_w_clip, 1)) {
                const float xw0 = ccw[0] * 1.35f, xw1 = ccw[1] * 1.35f, xw2 = ccw[2] * 1.35f;
                const bool out_l = (ccx[0] < -xw0) && (ccx[1] < -xw1) && (ccx[2] < -xw2);
                const bool out_r = (ccx[0] >  xw0) && (ccx[1] >  xw1) && (ccx[2] >  xw2);
                const bool out_b = (ccy[0] < -ccw[0]) && (ccy[1] < -ccw[1]) && (ccy[2] < -ccw[2]);
                const bool out_t = (ccy[0] >  ccw[0]) && (ccy[1] >  ccw[1]) && (ccy[2] >  ccw[2]);
                const bool out_n = (ccz[0] < -ccw[0]) && (ccz[1] < -ccw[1]) && (ccz[2] < -ccw[2]);
                const bool out_f = (ccz[0] >  ccw[0]) && (ccz[1] >  ccw[1]) && (ccz[2] >  ccw[2]);
                if (out_l || out_r || out_b || out_t || out_n || out_f) continue;

                SpuV3dTri* ot = alloc_out_tri();
                if (!ot) return;
                for (int m = 0; m < 3; m++) {
                    const float ndw = ccw[m];
                    const float invw = 1.0f / ndw;
                    ot->v[m].x = (ccx[m] * invw + 1.0f) * 256.0f + g_view_offx;
                    ot->v[m].y = 512.0f - (ccy[m] * invw + 1.0f) * 256.0f + g_view_offy;
                    ot->v[m].z = (ccz[m] * invw + 1.0f) * 0.5f;
                    ot->v[m].w = ndw;
                    ot->v[m].s = vert[m].uv[0];
                    ot->v[m].t = vert[m].uv[1];
                    ot->v[m].light = vert[m].light;
                }
                ot->flat = flat ? 1u : 0u;
                ot->tex4bpp = tex4bpp;
                ot->texIndex = texIndex;
                ot->blend = blend ? 1u : 0u;
                ot->texPageSmall = texPageSmall;
                ot->colorIndex = colorIndex;
                ot->palOffset = palOffset;
                ot->texscrollx = tsx;
                ot->texscrolly = tsy;
                ot->tex_mask_x = mask_x;
                ot->tex_mask_y = mask_y;
                ot->clip_l = (int16_t)g_view_left;
                ot->clip_t = (int16_t)g_view_top;
                ot->clip_r = (int16_t)g_view_right;
                ot->clip_b = (int16_t)g_view_bottom;
            } else {
                ClipVert cv[10];
                for (int m = 0; m < 3; m++) {
                    cv[m] = {ccx[m], ccy[m], ccz[m], ccw[m], vert[m].uv[0], vert[m].uv[1], vert[m].light};
                }
                const int nv = frustum_clip_w(cv, 3, cv);
                if (nv >= 3) {
                    SpuV3dVert pv[10];
                    for (int m = 0; m < nv; m++) {
                        const float ndw = cv[m].w;
                        const float invw = 1.0f / ndw;
                        pv[m].x = (cv[m].x * invw + 1.0f) * 256.0f + g_view_offx;
                        pv[m].y = 512.0f - (cv[m].y * invw + 1.0f) * 256.0f + g_view_offy;
                        pv[m].z = (cv[m].z * invw + 1.0f) * 0.5f;
                        pv[m].w = ndw;
                        pv[m].s = cv[m].s;
                        pv[m].t = cv[m].t;
                        pv[m].light = cv[m].light;
                    }
                    for (int j = 1; j < nv - 1; j++) {
                        SpuV3dTri* ot = alloc_out_tri();
                        if (!ot) return;
                        ot->v[0] = pv[0];
                        ot->v[1] = pv[j];
                        ot->v[2] = pv[j + 1];
                        ot->flat = flat ? 1u : 0u;
                        ot->tex4bpp = tex4bpp;
                        ot->texIndex = texIndex;
                        ot->blend = blend ? 1u : 0u;
                        ot->texPageSmall = texPageSmall;
                        ot->colorIndex = colorIndex;
                        ot->palOffset = palOffset;
                        ot->texscrollx = tsx;
                        ot->texscrolly = tsy;
                        ot->tex_mask_x = mask_x;
                        ot->tex_mask_y = mask_y;
                        ot->clip_l = (int16_t)g_view_left;
                        ot->clip_t = (int16_t)g_view_top;
                        ot->clip_r = (int16_t)g_view_right;
                        ot->clip_b = (int16_t)g_view_bottom;
                    }
                }
            }
        }
    }
}

static void process_dl(const SpuV3dJob& job) {
    m_dl_upload = job.dl_upload;
    for (int ps = 0; ps < 256; ps += 16) {
        const uint16_t* p = &job.dl[ps];
        switch (p[0]) {
        case 0x0000: return;
        case 0x0001: setCameraTransformation(p); break;
        case 0x0010: setLighting(p); break;
        case 0x0011: set3dFlags(p); break;
        case 0x0012: setCameraProjectionMatrix(p); break;
        case 0x0100: case 0x0101: recoverPolygonBlock(p, job.wrap_mask); break;
        case 0x0102: {
            uint16_t mini[16] = {};
            for (int i = 0; i < 7; i++) mini[i] = p[i];
            mini[7] = mini[11] = mini[15] = 0x7fff;
            recoverPolygonBlock(mini, job.wrap_mask);
            if (p[7] == 1 && p[8] == 0x0102) {
                uint16_t mini2[16] = {};
                for (int i = 0; i < 7; i++) mini2[i] = p[8 + i];
                mini2[7] = mini2[11] = mini2[15] = 0x7fff;
                recoverPolygonBlock(mini2, job.wrap_mask);
            }
            break;
        }
        default: break;
        }
    }
}

int main(uint64_t ctl_ea, uint64_t status_ea, uint64_t ring_ea, uint64_t) {
    static_assert(sizeof(SpuV3dCtl) == 128, "SpuV3dCtl must be 128 bytes");
    static_assert(sizeof(SpuV3dStatus) == 128, "SpuV3dStatus must be 128 bytes");
    static_assert((sizeof(SpuV3dTri) % 16) == 0, "SpuV3dTri must be 16-byte multiple");
    static_assert((sizeof(SpuV3dJob) % 16) == 0, "SpuV3dJob must be 16-byte multiple");

    spu_write_decrementer(0xFFFFFFFFu);
    dma_get_wait(&g_ctl, ctl_ea, sizeof(SpuV3dCtl), TAG_CTL);
    dma_get_wait(&g_status, status_ea, sizeof(SpuV3dStatus), TAG_CTL);
    g_vertsrom_ea = g_ctl.vertsrom_ea;
    g_vertsrom_words = g_ctl.vertsrom_words;
    g_tris_out_ea = g_ctl.tris_out_ea;
    reset_3d_state();

    uint32_t tail = 0;
    uint32_t dec_acc = 0;
    uint32_t jobs_done = 0;
    bool quit = false;

    while (!quit) {
        // Re-check PPU head before sleeping; never write back g_ctl (separate cache line!).
        dma_get_wait(&g_ctl, ctl_ea, sizeof(SpuV3dCtl), TAG_CTL);
        uint32_t head = g_ctl.head;
        if (tail == head) {
            spu_read_signal1();
            dma_get_wait(&g_ctl, ctl_ea, sizeof(SpuV3dCtl), TAG_CTL);
            head = g_ctl.head;
            if (tail == head) continue;
        }

        const uint32_t t0 = spu_read_decrementer();
        while (tail != head) {
            const uint32_t slot = tail & (SPU_V3D_JOB_QUEUE - 1u);
            const uint64_t job_ea = ring_ea + (uint64_t)slot * sizeof(SpuV3dJob);
            dma_get_wait(&g_job, job_ea, sizeof(SpuV3dJob), TAG_CTL);

            if (g_job.kind == SPU_V3D_JOB_DL) {
                process_dl(g_job);
                jobs_done++;
            } else if (g_job.kind == SPU_V3D_JOB_CLEAR) {
                reset_3d_state();
            } else if (g_job.kind == SPU_V3D_JOB_QUIT) {
                quit = true;
                tail++;
                break;
            }
            tail++;
        }
        // Flush any buffered triangles BEFORE fenced status update!
        flush_out_tris();
        const uint32_t t1 = spu_read_decrementer();
        dec_acc += (t0 - t1);

        // Publish updated tail + tri_count to SPU-owned cache line (never touches g_ctl.head!)
        g_status.tail = tail;
        g_status.tri_count = g_tri_count;
        g_status.spu_dec_ticks = dec_acc;
        g_status.spu_jobs_done = jobs_done;
        g_status.bad_geom = g_bad_geom;
        dma_putf_wait(&g_status, status_ea, sizeof(SpuV3dStatus), TAG_CTL);
    }

    spu_thread_exit(0);
    return 0;
}
