#include "ps3_spu_io.h"
#include "ps3_log.h"
#include "spu_io_shared.h"
#include "spu_images.h"

#include <chrono>
#include <cstring>

#ifdef __lv2ppu__
#include <sys/spu.h>
#include <lv2/spu.h>
#include <unistd.h>
#endif

namespace {

bool g_sys_init = false;
bool g_io_ready = false;
bool g_io_inflight = false;
uint32_t g_last_done = 0;
double g_io_wait_acc_ms = 0.0;
double g_spu0_acc_ms = 0.0;
uint32_t g_io_calls = 0;
uint32_t g_last_pc = 0;

SpuIoCtl g_ctl __attribute__((aligned(128)));
uint8_t  g_rom_aligned[0x8000] __attribute__((aligned(128)));

#ifdef __lv2ppu__
sysSpuImage g_img;
sys_spu_group_t g_group = 0;
sys_spu_thread_t g_thread = 0;
#endif

} // namespace

extern "C" {

bool ps3_spu_system_init(void) {
#ifdef __lv2ppu__
    if (g_sys_init) return true;
    s32 rc = sysSpuInitialize(6, 0);
    if (rc != 0) {
        PS3_LOGW("spu", "sysSpuInitialize(6,0) returned %d (continuing)", (int)rc);
    } else {
        PS3_LOGI("spu", "Cell BE SPUs initialized (6 SPE thread slots)");
    }
    g_sys_init = true;
    return true;
#else
    return false;
#endif
}

bool ps3_spu_io_init(const uint8_t* rom_32k) {
#ifdef __lv2ppu__
    if (g_io_ready) return true;
    if (!rom_32k) return false;
    ps3_spu_system_init();

    memset(&g_ctl, 0, sizeof(g_ctl));
    memcpy(g_rom_aligned, rom_32k, sizeof(g_rom_aligned));

    s32 rc = sysSpuImageImport(&g_img, spu_tlcs870_elf, SPU_IMAGE_PROTECT);
    if (rc != 0) {
        PS3_LOGE("spu0", "sysSpuImageImport failed rc=0x%X", (unsigned)rc);
        return false;
    }

    char gname[] = "samu_spu_io";
    sysSpuThreadGroupAttribute gattr;
    sysSpuThreadGroupAttributeInitialize(gattr);
    gattr.nsize = (u32)strlen(gname) + 1;
    gattr.name = gname;
    rc = sysSpuThreadGroupCreate(&g_group, 1, 100, &gattr);
    if (rc != 0) {
        PS3_LOGE("spu0", "sysSpuThreadGroupCreate failed rc=0x%X", (unsigned)rc);
        return false;
    }

    char tname[] = "tlcs870";
    sysSpuThreadAttribute tattr;
    sysSpuThreadAttributeInitialize(tattr);
    tattr.nsize = (u32)strlen(tname) + 1;
    tattr.name = tname;
    sysSpuThreadArgument targ;
    sysSpuThreadArgumentInitialize(targ);
    targ.arg0 = (u64)(uintptr_t)&g_ctl;

    rc = sysSpuThreadInitialize(&g_thread, g_group, 0, &g_img, &tattr, &targ);
    if (rc != 0) {
        PS3_LOGE("spu0", "sysSpuThreadInitialize failed rc=0x%X", (unsigned)rc);
        return false;
    }

    rc = sysSpuThreadGroupStart(g_group);
    if (rc != 0) {
        PS3_LOGE("spu0", "sysSpuThreadGroupStart failed rc=0x%X", (unsigned)rc);
        return false;
    }

    // Upload 32 KB firmware ROM to SPE 0 Local Store and reset TLCS-870
    g_ctl.rom_ea = (uint64_t)(uintptr_t)g_rom_aligned;
    g_ctl.cmd = SPU_IO_CMD_INIT;
    g_last_done = g_ctl.done;
    __sync_synchronize();
    sysSpuThreadWriteSignal(g_thread, 0, 1);

    uint32_t spins = 0;
    while (g_ctl.done == g_last_done) {
        usleep(50);
        if (++spins > 20000) {
            PS3_LOGE("spu0", "CMD_INIT timeout on SPE 0!");
            return false;
        }
    }
    __sync_synchronize();
    g_last_done = g_ctl.done;
    g_io_ready = true;
    g_io_inflight = false;
    PS3_LOGI("spu0", "TLCS-870 LIVE on Cell SPU 0 (tid=%u, pc=%04X, elf=%.1fKB)",
             (unsigned)g_thread, (unsigned)g_ctl.mcu_pc, sizeof(spu_tlcs870_elf) / 1024.0);
    return true;
#else
    (void)rom_32k;
    return false;
#endif
}

bool ps3_spu_io_ready(void) { return g_io_ready; }
bool ps3_spu_io_inflight(void) { return g_io_inflight; }

void ps3_spu_io_start(int cycles, bool int0_pulse, bool int0_clear,
                      const uint8_t* dpram_2k, const uint8_t* ports_8) {
#ifdef __lv2ppu__
    if (!g_io_ready || g_io_inflight) return;
    g_ctl.cmd = SPU_IO_CMD_RUN;
    g_ctl.cycles = (cycles > 0) ? (uint32_t)cycles : 0u;
    g_ctl.int0_pulse = int0_pulse ? 1u : 0u;
    g_ctl.int0_clear = int0_clear ? 1u : 0u;
    g_ctl.irq_raised = 0;
    g_ctl.dpram_dirty_out = 0;
    if (ports_8) memcpy(g_ctl.ports, ports_8, 8);
    if (dpram_2k) memcpy(g_ctl.dpram, dpram_2k, 2048);
    g_last_done = g_ctl.done;
    __sync_synchronize();
    g_io_inflight = true;
    sysSpuThreadWriteSignal(g_thread, 0, 1);
#else
    (void)cycles; (void)int0_pulse; (void)int0_clear; (void)dpram_2k; (void)ports_8;
#endif
}

uint32_t ps3_spu_io_wait(uint8_t* dpram_2k) {
#ifdef __lv2ppu__
    if (!g_io_ready || !g_io_inflight) return 0;
    auto t0 = std::chrono::steady_clock::now();
    volatile uint32_t* vdone = &g_ctl.done;
    uint32_t spins = 0;
    while (*vdone == g_last_done) {
        if (++spins > 50000) usleep(1);
        if (spins > 2000000) {
            PS3_LOGE("spu0", "CMD_RUN timeout on SPE 0 (pc=%04X)", (unsigned)g_ctl.mcu_pc);
            break;
        }
    }
    __sync_synchronize();
    auto t1 = std::chrono::steady_clock::now();
    g_io_wait_acc_ms += std::chrono::duration<double>(t1 - t0).count() * 1000.0;
    g_spu0_acc_ms += (double)g_ctl.spu_dec_ticks / 79800.0;
    g_io_calls++;
    g_last_pc = g_ctl.mcu_pc;
    g_last_done = g_ctl.done;
    g_io_inflight = false;
    if (g_ctl.dpram_dirty_out && dpram_2k) {
        memcpy(dpram_2k, g_ctl.dpram, 2048);
    }
    return g_ctl.irq_raised;
#else
    (void)dpram_2k;
    return 0;
#endif
}

void ps3_spu_io_prof_take(double* wait_ms, double* spu_ms, uint32_t* calls, uint32_t* last_pc) {
    if (wait_ms) *wait_ms = g_io_wait_acc_ms;
    if (spu_ms) *spu_ms = g_spu0_acc_ms;
    if (calls) *calls = g_io_calls;
    if (last_pc) *last_pc = g_last_pc;
    g_io_wait_acc_ms = 0.0;
    g_spu0_acc_ms = 0.0;
    g_io_calls = 0;
}

void ps3_spu_io_shutdown(void) {
#ifdef __lv2ppu__
    if (!g_io_ready) return;
    if (g_io_inflight) {
        PS3_LOGI("exit", "io: waiting inflight"); ps3_log_flush();
        ps3_spu_io_wait(nullptr);
    }
    g_ctl.cmd = SPU_IO_CMD_QUIT;
    g_last_done = g_ctl.done;
    __sync_synchronize();
    PS3_LOGI("exit", "io: signal quit"); ps3_log_flush();
    sysSpuThreadWriteSignal(g_thread, 0, 1);
    uint32_t spins = 0;
    while (g_ctl.done == g_last_done && ++spins < 2000) usleep(100);
    __sync_synchronize();
    if (g_ctl.done == g_last_done) {
        PS3_LOGW("exit", "io: CMD_QUIT timeout -> terminate"); ps3_log_flush();
        sysSpuThreadGroupTerminate(g_group, 0);
    }
    u32 cause = 0, status = 0;
    PS3_LOGI("exit", "io: join..."); ps3_log_flush();
    s32 jrc = sysSpuThreadGroupJoin(g_group, &cause, &status);
    PS3_LOGI("exit", "io: join rc=0x%X cause=%u status=%u", (unsigned)jrc, (unsigned)cause, (unsigned)status); ps3_log_flush();
    s32 crc = sysSpuImageClose(&g_img);
    PS3_LOGI("exit", "io: close rc=0x%X", (unsigned)crc); ps3_log_flush();
    g_io_ready = false;
#endif
}

} // extern "C"
