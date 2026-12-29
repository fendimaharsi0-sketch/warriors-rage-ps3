#include "ps3_spu_dsp.h"
#include "ps3_spu_io.h"
#include "ps3_log.h"
#include "spu_images.h"

#include <cstring>

#ifdef __lv2ppu__
#include <sys/spu.h>
#include <lv2/spu.h>
#include <unistd.h>
#endif

namespace {

bool g_dsp_ready = false;
bool g_inflight = false;
uint32_t g_last_done = 0;
uint32_t g_inflight_samples = 0;

SpuDspCtl   g_ctl __attribute__((aligned(128)));
SpuDspEvent g_ev_buf[SPU_DSP_MAX_EVENTS] __attribute__((aligned(128)));
int32_t     g_out_buf[SPU_DSP_MAX_SAMPLES * 2] __attribute__((aligned(128)));

#ifdef __lv2ppu__
sysSpuImage g_img;
sys_spu_group_t g_group = 0;
sys_spu_thread_t g_thread = 0;
#endif

} // namespace

extern "C" {

bool ps3_spu_dsp_init(const uint8_t* ram_128k, const uint8_t* rom_ptr, uint32_t rom_size) {
#ifdef __lv2ppu__
    if (g_dsp_ready) return true;
    if (!ram_128k || !rom_ptr || rom_size == 0) return false;
    if (((uintptr_t)ram_128k & 15u) != 0 || ((uintptr_t)rom_ptr & 15u) != 0) {
        PS3_LOGW("spu1", "L7A1045 buffers unaligned (ram=%p rom=%p); staying on PPU",
                 ram_128k, rom_ptr);
        return false;
    }
    ps3_spu_system_init();

    memset(&g_ctl, 0, sizeof(g_ctl));
    g_ctl.ram_ea = (uint64_t)(uintptr_t)ram_128k;
    g_ctl.rom_ea = (uint64_t)(uintptr_t)rom_ptr;
    g_ctl.ev_ea  = (uint64_t)(uintptr_t)g_ev_buf;
    g_ctl.out_ea = (uint64_t)(uintptr_t)g_out_buf;
    g_ctl.rom_size = rom_size;

    s32 rc = sysSpuImageImport(&g_img, spu_l7a1045_elf, SPU_IMAGE_PROTECT);
    if (rc != 0) {
        PS3_LOGE("spu1", "sysSpuImageImport(l7a1045) failed rc=0x%X", (unsigned)rc);
        return false;
    }

    char gname[] = "samu_spu_dsp";
    sysSpuThreadGroupAttribute gattr;
    sysSpuThreadGroupAttributeInitialize(gattr);
    gattr.nsize = (u32)strlen(gname) + 1;
    gattr.name = gname;
    rc = sysSpuThreadGroupCreate(&g_group, 1, 100, &gattr);
    if (rc != 0) {
        PS3_LOGE("spu1", "sysSpuThreadGroupCreate failed rc=0x%X", (unsigned)rc);
        return false;
    }

    char tname[] = "l7a1045";
    sysSpuThreadAttribute tattr;
    sysSpuThreadAttributeInitialize(tattr);
    tattr.nsize = (u32)strlen(tname) + 1;
    tattr.name = tname;
    sysSpuThreadArgument targ;
    sysSpuThreadArgumentInitialize(targ);
    targ.arg0 = (u64)(uintptr_t)&g_ctl;

    rc = sysSpuThreadInitialize(&g_thread, g_group, 0, &g_img, &tattr, &targ);
    if (rc != 0) {
        PS3_LOGE("spu1", "sysSpuThreadInitialize failed rc=0x%X", (unsigned)rc);
        return false;
    }

    rc = sysSpuThreadGroupStart(g_group);
    if (rc != 0) {
        PS3_LOGE("spu1", "sysSpuThreadGroupStart failed rc=0x%X", (unsigned)rc);
        return false;
    }

    g_ctl.cmd = SPU_DSP_CMD_INIT;
    g_last_done = g_ctl.done;
    __sync_synchronize();
    sysSpuThreadWriteSignal(g_thread, 0, 1);

    uint32_t spins = 0;
    while (g_ctl.done == g_last_done) {
        usleep(50);
        if (++spins > 20000) {
            PS3_LOGE("spu1", "L7A1045 CMD_INIT timeout on SPE 1!");
            return false;
        }
    }
    __sync_synchronize();
    g_last_done = g_ctl.done;
    g_dsp_ready = true;
    g_inflight = false;
    PS3_LOGI("spu1", "L7A1045 ASYNC DSP LIVE on Cell SPU 1 (tid=%u, elf=%.1fKB, 128KB RAM + 16KB cache + 1536 ev)",
             (unsigned)g_thread, sizeof(spu_l7a1045_elf) / 1024.0);
    return true;
#else
    (void)ram_128k; (void)rom_ptr; (void)rom_size;
    return false;
#endif
}

bool ps3_spu_dsp_ready(void) { return g_dsp_ready; }

void ps3_spu_dsp_wait(int32_t* out_stereo, uint32_t* out_samples, uint32_t* misses_out) {
#ifdef __lv2ppu__
    if (!g_dsp_ready || !g_inflight) {
        if (out_samples) *out_samples = 0;
        if (misses_out) *misses_out = 0;
        return;
    }
    uint32_t spins = 0;
    while (g_ctl.done == g_last_done) {
        if (++spins > 500000) usleep(10);
        if (spins > 1000000) {
            PS3_LOGE("spu1", "L7A1045 CMD_BATCH timeout on SPE 1!");
            g_inflight = false;
            if (out_samples) *out_samples = 0;
            return;
        }
    }
    __sync_synchronize();
    g_last_done = g_ctl.done;
    g_inflight = false;
    if (out_stereo && g_inflight_samples > 0) {
        memcpy(out_stereo, g_out_buf, g_inflight_samples * 2u * sizeof(int32_t));
    }
    if (out_samples) *out_samples = g_inflight_samples;
    if (misses_out) *misses_out = g_ctl.rom_misses;
#else
    (void)out_stereo; (void)out_samples; (void)misses_out;
#endif
}

void ps3_spu_dsp_submit(uint32_t total_samples, const SpuDspEvent* events,
                        uint32_t ev_count, uint32_t ram_gen) {
#ifdef __lv2ppu__
    if (!g_dsp_ready) return;
    if (g_inflight) ps3_spu_dsp_wait(nullptr, nullptr, nullptr);
    if (total_samples > SPU_DSP_MAX_SAMPLES) total_samples = SPU_DSP_MAX_SAMPLES;
    if (ev_count > SPU_DSP_MAX_EVENTS) ev_count = SPU_DSP_MAX_EVENTS;
    if (ev_count > 0 && events) {
        memcpy(g_ev_buf, events, ev_count * sizeof(SpuDspEvent));
    }
    g_ctl.total_samples = total_samples;
    g_ctl.ev_count = ev_count;
    g_ctl.ram_gen = ram_gen;
    g_ctl.rom_misses = 0;
    g_ctl.cmd = SPU_DSP_CMD_BATCH;
    g_inflight_samples = total_samples;
    g_last_done = g_ctl.done;
    __sync_synchronize();
    g_inflight = true;
    sysSpuThreadWriteSignal(g_thread, 0, 1);
#else
    (void)total_samples; (void)events; (void)ev_count; (void)ram_gen;
#endif
}

void ps3_spu_dsp_shutdown(void) {
#ifdef __lv2ppu__
    if (!g_dsp_ready) return;
    if (g_inflight) {
        PS3_LOGI("exit", "dsp: waiting inflight batch"); ps3_log_flush();
        ps3_spu_dsp_wait(nullptr, nullptr, nullptr);
    }
    g_ctl.cmd = SPU_DSP_CMD_QUIT;
    g_last_done = g_ctl.done;
    __sync_synchronize();
    PS3_LOGI("exit", "dsp: signal quit (tid=%u grp=%u)", (unsigned)g_thread, (unsigned)g_group); ps3_log_flush();
    sysSpuThreadWriteSignal(g_thread, 0, 1);
    uint32_t spins = 0;
    while (g_ctl.done == g_last_done && ++spins < 2000) usleep(100);
    __sync_synchronize();
    PS3_LOGI("exit", "dsp: wait done=%u last=%u spins=%u", (unsigned)g_ctl.done, (unsigned)g_last_done, (unsigned)spins); ps3_log_flush();
    if (g_ctl.done == g_last_done) {
        PS3_LOGW("exit", "dsp: CMD_QUIT timeout -> terminate"); ps3_log_flush();
        s32 trc = sysSpuThreadGroupTerminate(g_group, 0);
        PS3_LOGI("exit", "dsp: terminate rc=0x%X", (unsigned)trc); ps3_log_flush();
    }
    u32 cause = 0, status = 0;
    PS3_LOGI("exit", "dsp: join..."); ps3_log_flush();
    s32 jrc = sysSpuThreadGroupJoin(g_group, &cause, &status);
    PS3_LOGI("exit", "dsp: join rc=0x%X cause=%u status=%u", (unsigned)jrc, (unsigned)cause, (unsigned)status); ps3_log_flush();
    s32 crc = sysSpuImageClose(&g_img);
    PS3_LOGI("exit", "dsp: close rc=0x%X", (unsigned)crc); ps3_log_flush();
    g_dsp_ready = false;
#endif
}

} // extern "C"
