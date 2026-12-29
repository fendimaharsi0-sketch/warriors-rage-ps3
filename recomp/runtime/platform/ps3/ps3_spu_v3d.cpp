#include "ps3_spu_v3d.h"
#include "ps3_spu_io.h"
#include "ps3_rsx.h"
#include "ps3_log.h"
#include "spu_v3d_shared.h"
#include "spu_images.h"

#include <chrono>
#include <cstring>

#ifdef __lv2ppu__
#include <sys/spu.h>
#include <lv2/spu.h>
#include <unistd.h>
#endif

namespace {

bool g_v3d_ready = false;
uint32_t g_head = 0;
uint32_t g_jobs_pushed = 0;
uint32_t g_last_dec_ticks = 0;
uint32_t g_last_jobs_done = 0;
double g_wait_acc_ms = 0.0;

SpuV3dCtl    g_ctl    __attribute__((aligned(128)));
SpuV3dStatus g_status __attribute__((aligned(128)));
SpuV3dRing   g_ring   __attribute__((aligned(128)));
SpuV3dTri  g_tris_out[SPU_V3D_MAX_TRIS] __attribute__((aligned(128)));

#ifdef __lv2ppu__
sysSpuImage g_img;
sys_spu_group_t g_group = 0;
sys_spu_thread_t g_thread = 0;
#endif

static inline void wait_slot_free() {
#ifdef __lv2ppu__
    volatile uint32_t* vtail = &g_status.tail;
    uint32_t spins = 0;
    while ((g_head - *vtail) >= (SPU_V3D_JOB_QUEUE - 1u)) {
        if (++spins > 50000) usleep(1);
        if (spins > 2000000) {
            PS3_LOGE("spu2", "wait_slot_free TIMEOUT head=%u tail=%u", (unsigned)g_head, (unsigned)*vtail);
            ps3_log_flush();
            break;
        }
    }
#endif
}

} // namespace

extern "C" {

bool ps3_spu_v3d_init(const uint16_t* vertsrom_aligned, uint32_t vertsrom_words) {
#ifdef __lv2ppu__
    static_assert(sizeof(SpuV3dTri) == sizeof(Ps3Rsx3dTri), "SpuV3dTri must match Ps3Rsx3dTri");
    if (g_v3d_ready) return true;
    if (!vertsrom_aligned || !vertsrom_words) return false;
    ps3_spu_system_init();

    memset(&g_ctl, 0, sizeof(g_ctl));
    memset(&g_status, 0, sizeof(g_status));
    memset(&g_ring, 0, sizeof(g_ring));
    g_ctl.vertsrom_ea = (uint64_t)(uintptr_t)vertsrom_aligned;
    g_ctl.vertsrom_words = vertsrom_words;
    g_ctl.tris_out_ea = (uint64_t)(uintptr_t)g_tris_out;
    g_head = 0;
    g_jobs_pushed = 0;

    s32 rc = sysSpuImageImport(&g_img, spu_video3d_elf, SPU_IMAGE_PROTECT);
    if (rc != 0) {
        PS3_LOGE("spu2", "sysSpuImageImport failed rc=0x%X", (unsigned)rc);
        return false;
    }

    char gname[] = "samu_spu_v3d";
    sysSpuThreadGroupAttribute gattr;
    sysSpuThreadGroupAttributeInitialize(gattr);
    gattr.nsize = (u32)strlen(gname) + 1;
    gattr.name = gname;
    rc = sysSpuThreadGroupCreate(&g_group, 1, 100, &gattr);
    if (rc != 0) {
        PS3_LOGE("spu2", "sysSpuThreadGroupCreate failed rc=0x%X", (unsigned)rc);
        return false;
    }

    char tname[] = "video3d";
    sysSpuThreadAttribute tattr;
    sysSpuThreadAttributeInitialize(tattr);
    tattr.nsize = (u32)strlen(tname) + 1;
    tattr.name = tname;
    sysSpuThreadArgument targ;
    sysSpuThreadArgumentInitialize(targ);
    targ.arg0 = (u64)(uintptr_t)&g_ctl;
    targ.arg1 = (u64)(uintptr_t)&g_status;
    targ.arg2 = (u64)(uintptr_t)&g_ring;

    rc = sysSpuThreadInitialize(&g_thread, g_group, 0, &g_img, &tattr, &targ);
    if (rc != 0) {
        PS3_LOGE("spu2", "sysSpuThreadInitialize failed rc=0x%X", (unsigned)rc);
        return false;
    }

    rc = sysSpuThreadGroupStart(g_group);
    if (rc != 0) {
        PS3_LOGE("spu2", "sysSpuThreadGroupStart failed rc=0x%X", (unsigned)rc);
        return false;
    }

    g_v3d_ready = true;
    PS3_LOGI("spu2", "VIDEO3D ASYNC GEOM LIVE on Cell SPU 2 (tid=%u, elf=%.1fKB, max_tris=%u, q=%u)",
             (unsigned)g_thread, sizeof(spu_video3d_elf) / 1024.0, (unsigned)SPU_V3D_MAX_TRIS, (unsigned)SPU_V3D_JOB_QUEUE);
    return true;
#else
    (void)vertsrom_aligned; (void)vertsrom_words;
    return false;
#endif
}

bool ps3_spu_v3d_ready(void) { return g_v3d_ready; }

void ps3_spu_v3d_submit_dl(uint32_t dl_upload, const uint16_t* wrap_mask_32, const uint16_t* dl_256) {
#ifdef __lv2ppu__
    if (!g_v3d_ready) return;
    wait_slot_free();
    SpuV3dJob& j = g_ring.jobs[g_head & (SPU_V3D_JOB_QUEUE - 1u)];
    j.kind = SPU_V3D_JOB_DL;
    j.dl_upload = dl_upload;
    memcpy(j.wrap_mask, wrap_mask_32, sizeof(j.wrap_mask));
    memcpy(j.dl, dl_256, sizeof(j.dl));
    g_head++;
    g_jobs_pushed++;
    g_ctl.head = g_head;
    __sync_synchronize();
    sysSpuThreadWriteSignal(g_thread, 0, 1);
#else
    (void)dl_upload; (void)wrap_mask_32; (void)dl_256;
#endif
}

void ps3_spu_v3d_submit_clear(void) {
#ifdef __lv2ppu__
    if (!g_v3d_ready) return;
    wait_slot_free();
    SpuV3dJob& j = g_ring.jobs[g_head & (SPU_V3D_JOB_QUEUE - 1u)];
    j.kind = SPU_V3D_JOB_CLEAR;
    g_head++;
    g_ctl.head = g_head;
    __sync_synchronize();
    sysSpuThreadWriteSignal(g_thread, 0, 1);
#endif
}

const Ps3Rsx3dTri* ps3_spu_v3d_wait(uint32_t* out_count) {
#ifdef __lv2ppu__
    if (!g_v3d_ready) { if (out_count) *out_count = 0; return nullptr; }
    volatile uint32_t* vtail = &g_status.tail;
    if (*vtail != g_head) {
        auto t0 = std::chrono::steady_clock::now();
        uint32_t spins = 0;
        while (*vtail != g_head) {
            if (++spins > 50000) usleep(1);
            if (spins > 2000000) {
                PS3_LOGE("spu2", "WAIT TIMEOUT head=%u tail=%u tris=%u",
                         (unsigned)g_head, (unsigned)*vtail, (unsigned)g_status.tri_count);
                ps3_log_flush();
                break;
            }
        }
        auto t1 = std::chrono::steady_clock::now();
        g_wait_acc_ms += std::chrono::duration<double>(t1 - t0).count() * 1000.0;
    }
    __sync_synchronize();
    if (out_count) *out_count = g_status.tri_count;
    return reinterpret_cast<const Ps3Rsx3dTri*>(g_tris_out);
#else
    if (out_count) *out_count = 0;
    return nullptr;
#endif
}

uint32_t ps3_spu_v3d_tri_count(void) {
    return g_v3d_ready ? g_status.tri_count : 0u;
}

void ps3_spu_v3d_prof_take(double* wait_ms, double* spu_ms, uint32_t* jobs) {
    if (wait_ms) *wait_ms = g_wait_acc_ms;
    g_wait_acc_ms = 0.0;
    const uint32_t cur_dec = g_status.spu_dec_ticks;
    const uint32_t cur_jobs = g_status.spu_jobs_done;
    if (spu_ms) *spu_ms = (double)(cur_dec - g_last_dec_ticks) / 79800.0;
    if (jobs) *jobs = cur_jobs - g_last_jobs_done;
    g_last_dec_ticks = cur_dec;
    g_last_jobs_done = cur_jobs;
}

void ps3_spu_v3d_shutdown(void) {
#ifdef __lv2ppu__
    if (!g_v3d_ready) return;
    PS3_LOGI("exit", "v3d: waiting inflight head=%u tail=%u", (unsigned)g_head, (unsigned)g_status.tail); ps3_log_flush();
    ps3_spu_v3d_wait(nullptr);
    SpuV3dJob& j = g_ring.jobs[g_head & (SPU_V3D_JOB_QUEUE - 1u)];
    j.kind = SPU_V3D_JOB_QUIT;
    g_head++;
    g_ctl.head = g_head;
    __sync_synchronize();
    PS3_LOGI("exit", "v3d: signal quit (tid=%u grp=%u)", (unsigned)g_thread, (unsigned)g_group); ps3_log_flush();
    sysSpuThreadWriteSignal(g_thread, 0, 1);
    volatile uint32_t* vtail = &g_status.tail;
    uint32_t spins = 0;
    while (*vtail != g_head && ++spins < 2000) usleep(100);
    if (*vtail != g_head) {
        PS3_LOGW("exit", "v3d: QUIT timeout -> terminate"); ps3_log_flush();
        sysSpuThreadGroupTerminate(g_group, 0);
    }
    u32 cause = 0, status = 0;
    PS3_LOGI("exit", "v3d: join..."); ps3_log_flush();
    s32 jrc = sysSpuThreadGroupJoin(g_group, &cause, &status);
    PS3_LOGI("exit", "v3d: join rc=0x%X cause=%u status=%u", (unsigned)jrc, (unsigned)cause, (unsigned)status); ps3_log_flush();
    s32 crc = sysSpuImageClose(&g_img);
    PS3_LOGI("exit", "v3d: close rc=0x%X", (unsigned)crc); ps3_log_flush();
    g_v3d_ready = false;
#endif
}

} // extern "C"
