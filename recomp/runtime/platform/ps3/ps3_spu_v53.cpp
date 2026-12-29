#include "ps3_spu_v53.h"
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

bool g_v53_ready = false;
volatile bool g_ram_dirty = true;
uint32_t g_last_done = 0;

SpuV53Ctl   g_ctl __attribute__((aligned(128)));
SpuV53Event g_ev_buf[SPU_V53_EV_MAX] __attribute__((aligned(128)));

#ifdef __lv2ppu__
sysSpuImage g_img;
sys_spu_group_t g_group = 0;
sys_spu_thread_t g_thread = 0;

bool wait_done(const char* what) {
    uint32_t spins = 0;
    while (g_ctl.done == g_last_done) {
        if (++spins > 500) usleep(10);
        if (spins > 200000) {
            PS3_LOGE("spu1", "V53A %s timeout on SPE 1 (cs:ip=%04X:%04X)!",
                     what, (unsigned)g_ctl.dbg_cs, (unsigned)g_ctl.dbg_ip);
            return false;
        }
    }
    __sync_synchronize();
    g_last_done = g_ctl.done;
    return true;
}
#endif

} // namespace

extern "C" {

bool ps3_spu_v53_init(uint8_t* soundram_2mb) {
#if defined(__lv2ppu__) && defined(PS3_BUILD_SPU_V53)
    if (g_v53_ready) return true;
    if (!soundram_2mb) return false;
    if (((uintptr_t)soundram_2mb & 15u) != 0) {
        PS3_LOGE("spu1", "soundram_2mb not 16B aligned (%p)", soundram_2mb);
        return false;
    }
    ps3_spu_system_init();

    memset(&g_ctl, 0, sizeof(g_ctl));
    g_ctl.soundram_ea = (uint64_t)(uintptr_t)soundram_2mb;
    g_ctl.ev_buf_ea = (uint64_t)(uintptr_t)g_ev_buf;

    s32 rc = sysSpuImageImport(&g_img, spu_v53a_elf, SPU_IMAGE_PROTECT);
    if (rc != 0) {
        PS3_LOGE("spu1", "sysSpuImageImport failed rc=0x%X", (unsigned)rc);
        return false;
    }

    char gname[] = "samu_spu_v53";
    sysSpuThreadGroupAttribute gattr;
    sysSpuThreadGroupAttributeInitialize(gattr);
    gattr.nsize = (u32)strlen(gname) + 1;
    gattr.name = gname;
    rc = sysSpuThreadGroupCreate(&g_group, 1, 100, &gattr);
    if (rc != 0) {
        PS3_LOGE("spu1", "sysSpuThreadGroupCreate failed rc=0x%X", (unsigned)rc);
        return false;
    }

    char tname[] = "v53a";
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

    g_ctl.cmd = SPU_V53_CMD_INIT;
    g_last_done = g_ctl.done;
    __sync_synchronize();
    sysSpuThreadWriteSignal(g_thread, 0, 1);
    if (!wait_done("CMD_INIT")) return false;

    g_v53_ready = true;
    g_ram_dirty = true;
    PS3_LOGI("spu1", "NEC V53A LIVE on Cell SPU 1 (tid=%u, elf=%.1fKB)",
             (unsigned)g_thread, sizeof(spu_v53a_elf) / 1024.0);
    return true;
#else
    (void)soundram_2mb;
    return false;
#endif
}

bool ps3_spu_v53_ready(void) { return g_v53_ready; }
void ps3_spu_v53_mark_ram_dirty(void) { g_ram_dirty = true; }

void ps3_spu_v53_set_running(bool on, uint64_t base_time) {
#ifdef __lv2ppu__
    if (!g_v53_ready) return;
    g_ctl.base_time = base_time;
    g_ctl.cmd = on ? SPU_V53_CMD_START : SPU_V53_CMD_STOP;
    g_last_done = g_ctl.done;
    __sync_synchronize();
    sysSpuThreadWriteSignal(g_thread, 0, 1);
    wait_done(on ? "CMD_START" : "CMD_STOP");
    g_ram_dirty = true;
#else
    (void)on; (void)base_time;
#endif
}

void ps3_spu_v53_run(uint64_t* base_time, uint64_t target_time, uint64_t* next_drq_mc,
                     const uint16_t main_latch[2], uint16_t sound_latch[2],
                     const uint16_t dsp_regs[8], bool irq5_assert, bool* irq5_ack,
                     bool dma_running, SpuV53Event* out_ev, uint32_t* out_ev_count,
                     bool* out_more, uint16_t* out_cs, uint16_t* out_ip,
                     uint32_t* out_dma_words, uint32_t* out_keyons, uint32_t* out_misses) {
#ifdef __lv2ppu__
    if (!g_v53_ready) return;
    g_ctl.base_time = *base_time;
    g_ctl.target_time = target_time;
    g_ctl.next_drq_mc = *next_drq_mc;
    g_ctl.main_latch[0] = main_latch[0];
    g_ctl.main_latch[1] = main_latch[1];
    g_ctl.sound_latch[0] = sound_latch[0];
    g_ctl.sound_latch[1] = sound_latch[1];
    memcpy(g_ctl.dsp_regs, dsp_regs, 16);
    g_ctl.irq5_assert = irq5_assert ? 1u : 0u;
    g_ctl.dma_running = dma_running ? 1u : 0u;
    g_ctl.ram_dirty_in = g_ram_dirty ? 1u : 0u;
    g_ram_dirty = false;
    g_ctl.ev_count = 0;
    g_ctl.more = 0;
    g_ctl.cmd = SPU_V53_CMD_RUN;
    g_last_done = g_ctl.done;
    __sync_synchronize();
    sysSpuThreadWriteSignal(g_thread, 0, 1);

    if (!wait_done("CMD_RUN")) return;

    *base_time = g_ctl.base_time;
    *next_drq_mc = g_ctl.next_drq_mc;
    sound_latch[0] = g_ctl.sound_latch[0];
    sound_latch[1] = g_ctl.sound_latch[1];
    if (irq5_ack) *irq5_ack = g_ctl.irq5_ack != 0;
    uint32_t cnt = g_ctl.ev_count;
    if (cnt > SPU_V53_EV_MAX) cnt = SPU_V53_EV_MAX;
    if (cnt > 0 && out_ev) memcpy(out_ev, g_ev_buf, cnt * sizeof(SpuV53Event));
    if (out_ev_count) *out_ev_count = cnt;
    if (out_more) *out_more = g_ctl.more != 0;
    if (out_cs) *out_cs = g_ctl.dbg_cs;
    if (out_ip) *out_ip = g_ctl.dbg_ip;
    if (out_dma_words) *out_dma_words = g_ctl.dbg_dma_words;
    if (out_keyons) *out_keyons = g_ctl.dbg_keyons;
    if (out_misses) *out_misses = g_ctl.dbg_misses;
#else
    (void)base_time; (void)target_time; (void)next_drq_mc; (void)main_latch; (void)sound_latch;
    (void)dsp_regs; (void)irq5_assert; (void)irq5_ack; (void)dma_running; (void)out_ev;
    (void)out_ev_count; (void)out_more; (void)out_cs; (void)out_ip; (void)out_dma_words;
    (void)out_keyons; (void)out_misses;
#endif
}

void ps3_spu_v53_shutdown(void) {
#ifdef __lv2ppu__
    if (!g_v53_ready) return;
    g_ctl.cmd = SPU_V53_CMD_QUIT;
    g_last_done = g_ctl.done;
    __sync_synchronize();
    sysSpuThreadWriteSignal(g_thread, 0, 1);
    u32 cause = 0, status = 0;
    sysSpuThreadGroupJoin(g_group, &cause, &status);
    sysSpuImageClose(&g_img);
    g_v53_ready = false;
#endif
}

} // extern "C"
