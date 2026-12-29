#include "ps3_async.h"
#include "ps3_log.h"
#include "../../hw.h"

#include <chrono>
#include <cstring>

#ifdef __lv2ppu__
#include <sys/thread.h>
#include <sys/sem.h>
#endif

extern "C" void sound_run_to(uint64_t target_tick);

namespace {

bool g_active = false;
bool g_inflight = false;
volatile bool g_quit = false;
volatile uint64_t g_target_tick = 0;

#ifdef __lv2ppu__
sys_ppu_thread_t g_tid = 0;
sys_sem_t g_sem_go = 0;
sys_sem_t g_sem_done = 0;

bool is_worker_thread() {
    if (!g_active) return false;
    sys_ppu_thread_t me = 0;
    sysThreadGetId(&me);
    return me == g_tid;
}

double g_io_acc_ms = 0.0;
double g_sn_acc_ms = 0.0;

void worker_entry(void*) {
    PS3_LOGI("ppu2", "Cell PPU Thread 1 worker started (dedicated V53A+DSP pipeline)");
    u32 it = 0;
    for (;;) {
        if (sysSemWait(g_sem_go, 0) != 0) break;
        if (g_quit) {
            sysSemPost(g_sem_done, 1);
            break;
        }
        uint64_t tk = g_target_tick;
        auto t1 = std::chrono::steady_clock::now();
        sound_run_to(tk);
        auto t2 = std::chrono::steady_clock::now();
        it++;
        double sn_ms = std::chrono::duration<double>(t2 - t1).count() * 1000.0;
        g_sn_acc_ms += sn_ms;
        if (it <= 2 || sn_ms > 100.0) {
            PS3_LOGI("ppu2", "it=%u snd=%.1fms", it, sn_ms);
            ps3_log_flush();
        }
        sysSemPost(g_sem_done, 1);
    }
    sysThreadExit(0);
}
#endif

} // namespace

extern "C" {

void ps3_async_init(void) {
#ifdef __lv2ppu__
    if (g_active) return;
    sys_sem_attr_t attr;
    memset(&attr, 0, sizeof(attr));
    attr.attr_protocol = SYS_SEM_ATTR_PROTOCOL;
    attr.attr_pshared = SYS_SEM_ATTR_PSHARED;
    if (sysSemCreate(&g_sem_go, &attr, 0, 1) != 0 || sysSemCreate(&g_sem_done, &attr, 0, 1) != 0) {
        PS3_LOGW("ppu2", "sysSemCreate failed; falling back to single-thread");
        return;
    }
    g_quit = false;
    g_inflight = false;
    char name[] = "samu_snd_io";
    if (sysThreadCreate(&g_tid, worker_entry, nullptr, 1001, 256 * 1024, THREAD_JOINABLE, name) != 0) {
        PS3_LOGW("ppu2", "sysThreadCreate failed; falling back to single-thread");
        sysSemDestroy(g_sem_go);
        sysSemDestroy(g_sem_done);
        return;
    }
    g_active = true;
    PS3_LOGI("ppu2", "dual-thread PPU ready (tid=%llu)", (unsigned long long)g_tid);
#endif
}

bool ps3_async_active(void) { return g_active; }
bool ps3_async_is_worker(void) {
#ifdef __lv2ppu__
    return is_worker_thread();
#else
    return false;
#endif
}

void ps3_async_start(uint64_t target_tick) {
#ifdef __lv2ppu__
    if (!g_active || g_inflight || is_worker_thread()) return;
    g_target_tick = target_tick;
    g_inflight = true;
    sysSemPost(g_sem_go, 1);
#else
    (void)target_tick;
#endif
}

void ps3_async_wait(void) {
#ifdef __lv2ppu__
    if (!g_active || !g_inflight || is_worker_thread()) return;
    sysSemWait(g_sem_done, 0);
    g_inflight = false;
#endif
}

void ps3_async_prof_take(double* io_ms, double* sn_ms) {
    if (io_ms) *io_ms = g_io_acc_ms;
    if (sn_ms) *sn_ms = g_sn_acc_ms;
    g_io_acc_ms = 0.0;
    g_sn_acc_ms = 0.0;
}

void ps3_async_shutdown(void) {
#ifdef __lv2ppu__
    if (!g_active) return;
    ps3_async_wait();
    g_quit = true;
    sysSemPost(g_sem_go, 1);
    sysSemWait(g_sem_done, 0);
    u64 ret = 0;
    sysThreadJoin(g_tid, &ret);
    sysSemDestroy(g_sem_go);
    sysSemDestroy(g_sem_done);
    g_active = false;
#endif
}

} // extern "C"
