#include "ps3_log.h"

#include <cstdarg>
#include <cstdio>
#include <cstring>
#include <ctime>

#ifdef __lv2ppu__
#include <ppu-lv2.h>
#include <sys/memory.h>
#include <sys/systime.h>
#include <sys/thread.h>
#include <sys/sem.h>
#endif

namespace {

FILE* g_fp = nullptr;
char g_log_path[256] = {};
constexpr unsigned LOG_BUF_SZ = 65536;
char g_buf[2][LOG_BUF_SZ];
volatile unsigned g_buf_used[2] = {};
volatile int g_front = 0;

#ifdef __lv2ppu__
bool g_writer_ok = false;
volatile bool g_writer_quit = false;
sys_ppu_thread_t g_log_tid = 0;
sys_sem_t g_log_mtx = 0;
sys_sem_t g_log_wake = 0;

void log_lock()   { if (g_writer_ok) sysSemWait(g_log_mtx, 0); }
void log_unlock() { if (g_writer_ok) sysSemPost(g_log_mtx, 1); }

void log_writer_entry(void*) {
    for (;;) {
        sysSemWait(g_log_wake, 0);
        for (;;) {
            int back = -1;
            unsigned len = 0;
            sysSemWait(g_log_mtx, 0);
            int cur_back = g_front ^ 1;
            if (g_buf_used[cur_back] > 0) {
                back = cur_back;
                len = g_buf_used[cur_back];
            } else if (g_buf_used[g_front] > 0) {
                back = g_front;
                len = g_buf_used[g_front];
                g_front ^= 1;
            }
            sysSemPost(g_log_mtx, 1);
            if (back < 0) break;
            if (g_fp && len) {
                fwrite(g_buf[back], 1, len, g_fp);
                fflush(g_fp);
            }
            sysSemWait(g_log_mtx, 0);
            g_buf_used[back] = 0;
            sysSemPost(g_log_mtx, 1);
        }
        if (g_writer_quit) break;
    }
    sysThreadExit(0);
}
#endif

Ps3State g_subsys[PS3_SYS_COUNT] = {};
char g_last_alert[128] = "none";
uint32_t g_err_count = 0;
uint32_t g_warn_count = 0;
uint32_t g_seq = 0;
uint64_t g_t0_sec = 0;

const char* level_name(Ps3LogLevel lv) {
    switch (lv) {
    case PS3_LOG_ERROR:   return "ERROR";
    case PS3_LOG_WARNING: return "WARN ";
    case PS3_LOG_INFO:    return "INFO ";
    case PS3_LOG_DEBUG:   return "DEBUG";
    default:              return "???? ";
    }
}

uint64_t now_ms() {
#ifdef __lv2ppu__
    u64 sec = 0, nsec = 0;
    sysGetCurrentTime(&sec, &nsec);
    if (!g_t0_sec) g_t0_sec = sec;
    return (uint64_t)((sec - g_t0_sec) * 1000ull + nsec / 1000000ull);
#else
    return (uint64_t)clock() * 1000ull / (uint64_t)CLOCKS_PER_SEC;
#endif
}

void buf_append(const char* s, unsigned n) {
    if (!g_fp || !n) return;
#ifdef __lv2ppu__
    if (g_writer_ok) {
        bool wake = false;
        log_lock();
        int fi = g_front;
        if (g_buf_used[fi] + n <= LOG_BUF_SZ) {
            memcpy(g_buf[fi] + g_buf_used[fi], s, n);
            g_buf_used[fi] += n;
            if (g_buf_used[fi] >= LOG_BUF_SZ / 2) wake = true;
        } else if (g_buf_used[fi ^ 1] == 0 && n <= LOG_BUF_SZ) {
            // Front full & back empty -> swap instantly, zero blocking on PPU 0!
            g_front = fi ^ 1;
            memcpy(g_buf[g_front], s, n);
            g_buf_used[g_front] = n;
            wake = true;
        }
        // Else both 64 KB buffers are full because HDD is stalled -> drop line rather than freeze gameplay!
        log_unlock();
        if (wake) sysSemPost(g_log_wake, 1);
        return;
    }
#endif
    if (n >= LOG_BUF_SZ) {
        fwrite(s, 1, n, g_fp);
        fflush(g_fp);
        return;
    }
    if (g_buf_used[0] + n > LOG_BUF_SZ) {
        fwrite(g_buf[0], 1, g_buf_used[0], g_fp);
        fflush(g_fp);
        g_buf_used[0] = 0;
    }
    memcpy(g_buf[0] + g_buf_used[0], s, n);
    g_buf_used[0] += n;
}

} // namespace

extern "C" {

void ps3_log_init(const char* log_path) {
    if (g_fp) return;
    if (log_path && *log_path) {
        strncpy(g_log_path, log_path, sizeof(g_log_path) - 1);
        // Keep previous run as .old.log
        char old_path[272];
        snprintf(old_path, sizeof(old_path), "%s.old", g_log_path);
        remove(old_path);
        rename(g_log_path, old_path);
        g_fp = fopen(g_log_path, "wb");
    }
    g_buf_used[0] = g_buf_used[1] = 0;
    g_front = 0;
#ifdef __lv2ppu__
    if (g_fp) {
        sys_sem_attr_t attr;
        memset(&attr, 0, sizeof(attr));
        attr.attr_protocol = SYS_SEM_ATTR_PROTOCOL;
        attr.attr_pshared = SYS_SEM_ATTR_PSHARED;
        if (sysSemCreate(&g_log_mtx, &attr, 1, 1) == 0 &&
            sysSemCreate(&g_log_wake, &attr, 0, 1) == 0) {
            g_writer_quit = false;
            char name[] = "samu_log_io";
            if (sysThreadCreate(&g_log_tid, log_writer_entry, nullptr, 2000, 64 * 1024, THREAD_JOINABLE, name) == 0) {
                g_writer_ok = true;
            } else {
                sysSemDestroy(g_log_mtx);
                sysSemDestroy(g_log_wake);
            }
        }
    }
#endif
    g_subsys[PS3_SYS_LOG] = g_fp ? PS3_STATE_RUNNING : PS3_STATE_DEGRADED;
    PS3_LOGI("log", "initialized file=%s (async_io=%d)",
             g_fp ? g_log_path : "(tty only)",
#ifdef __lv2ppu__
             g_writer_ok ? 1 : 0
#else
             0
#endif
    );
    ps3_log_flush();
}

void ps3_log_flush(void) {
    if (!g_fp) return;
#ifdef __lv2ppu__
    if (g_writer_ok) {
        bool wake = false;
        log_lock();
        if (g_buf_used[g_front] > 0 && g_buf_used[g_front ^ 1] == 0) {
            g_front ^= 1;
            wake = true;
        } else if (g_buf_used[g_front ^ 1] > 0) {
            wake = true;
        }
        log_unlock();
        if (wake) sysSemPost(g_log_wake, 1);
        return;
    }
#endif
    if (!g_buf_used[0]) return;
    fwrite(g_buf[0], 1, g_buf_used[0], g_fp);
    fflush(g_fp);
    g_buf_used[0] = 0;
}

void ps3_log_shutdown(void) {
#ifdef __lv2ppu__
    if (g_writer_ok) {
        g_writer_quit = true;
        sysSemPost(g_log_wake, 1);
        u64 ret = 0;
        sysThreadJoin(g_log_tid, &ret);
        sysSemDestroy(g_log_mtx);
        sysSemDestroy(g_log_wake);
        g_writer_ok = false;
    }
#endif
    if (g_fp) {
        for (int i = 0; i < 2; i++) {
            if (g_buf_used[i]) {
                fwrite(g_buf[i], 1, g_buf_used[i], g_fp);
                g_buf_used[i] = 0;
            }
        }
        fflush(g_fp);
        fclose(g_fp);
        g_fp = nullptr;
    }
}

void ps3_log_raw(const char* buf, unsigned len) {
    if (!buf || !len) return;
    fwrite(buf, 1, len, stdout);
    buf_append(buf, len);
}

void ps3_log_write(Ps3LogLevel level, const char* tag, const char* fmt, ...) {
    char msg[512];
    va_list ap;
    va_start(ap, fmt);
    vsnprintf(msg, sizeof(msg), fmt, ap);
    va_end(ap);

    if (level == PS3_LOG_ERROR) {
        g_err_count++;
        snprintf(g_last_alert, sizeof(g_last_alert), "E:%s: %.96s", tag ? tag : "?", msg);
    } else if (level == PS3_LOG_WARNING) {
        g_warn_count++;
        if (g_err_count == 0) {
            snprintf(g_last_alert, sizeof(g_last_alert), "W:%s: %.96s", tag ? tag : "?", msg);
        }
    }

    char line[640];
    int n = snprintf(line, sizeof(line), "[%05u %7llums][%s][%s] %s\n",
                     ++g_seq, (unsigned long long)now_ms(), level_name(level), tag ? tag : "?", msg);
    if (n > 0) {
        if (n >= (int)sizeof(line)) n = (int)sizeof(line) - 1;
        fwrite(line, 1, (size_t)n, stdout);
        buf_append(line, (unsigned)n);
        if (level <= PS3_LOG_WARNING) ps3_log_flush();
    }
}

void ps3_subsys_set(Ps3Subsys s, Ps3State st, const char* detail) {
    if (s < 0 || s >= PS3_SYS_COUNT) return;
    g_subsys[s] = st;
    if (detail && *detail) {
        Ps3LogLevel lv = (st == PS3_STATE_FAILED) ? PS3_LOG_ERROR
                       : (st == PS3_STATE_DEGRADED) ? PS3_LOG_WARNING
                       : PS3_LOG_INFO;
        ps3_log_write(lv, "subsys", "%s -> %s (%s)", ps3_subsys_short_name(s), ps3_state_short_name(st), detail);
    }
}

Ps3State ps3_subsys_get(Ps3Subsys s) {
    return (s >= 0 && s < PS3_SYS_COUNT) ? g_subsys[s] : PS3_STATE_UNINIT;
}

const char* ps3_subsys_short_name(Ps3Subsys s) {
    static const char* k[PS3_SYS_COUNT] = {
        "LOG", "MEM", "ROM", "CART", "2D", "3D", "AUD", "IO", "PAD", "RSX", "GAME"
    };
    return (s >= 0 && s < PS3_SYS_COUNT) ? k[s] : "?";
}

const char* ps3_state_short_name(Ps3State st) {
    static const char* k[6] = {"UNINIT", "INIT", "READY", "RUN", "WARN", "FAIL"};
    return (st >= 0 && st < 6) ? k[st] : "?";
}

const char* ps3_log_last_alert(void) { return g_last_alert; }
uint32_t ps3_log_error_count(void) { return g_err_count; }
uint32_t ps3_log_warning_count(void) { return g_warn_count; }
const char* ps3_log_path(void) { return g_log_path; }

uint32_t ps3_mem_total_kb(void) {
#ifdef __lv2ppu__
    struct { u32 total; u32 avail; } info = {};
    lv2syscall1(352, (u64)&info); // sys_memory_get_user_memory_size
    return info.total / 1024u;
#else
    return 0;
#endif
}

uint32_t ps3_mem_avail_kb(void) {
#ifdef __lv2ppu__
    struct { u32 total; u32 avail; } info = {};
    lv2syscall1(352, (u64)&info); // sys_memory_get_user_memory_size
    return info.avail / 1024u;
#else
    return 0;
#endif
}

} // extern "C"
