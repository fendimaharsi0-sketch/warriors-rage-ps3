#pragma once
#include <stdint.h>

#ifdef __cplusplus
extern "C" {
#endif

enum Ps3LogLevel {
    PS3_LOG_ERROR   = 0,
    PS3_LOG_WARNING = 1,
    PS3_LOG_INFO    = 2,
    PS3_LOG_DEBUG   = 3,
};

enum Ps3Subsys {
    PS3_SYS_LOG = 0,
    PS3_SYS_MEM,
    PS3_SYS_ROM,
    PS3_SYS_CART,
    PS3_SYS_VIDEO2D,
    PS3_SYS_VIDEO3D,
    PS3_SYS_AUDIO,
    PS3_SYS_IOMCU,
    PS3_SYS_INPUT,
    PS3_SYS_RSX,
    PS3_SYS_GAME,
    PS3_SYS_COUNT
};

// Matches AGENTS.md section 5.3 feature status states.
enum Ps3State {
    PS3_STATE_UNINIT   = 0,
    PS3_STATE_INITING  = 1,
    PS3_STATE_READY    = 2,
    PS3_STATE_RUNNING  = 3,
    PS3_STATE_DEGRADED = 4,
    PS3_STATE_FAILED   = 5,
};

void ps3_log_init(const char* log_path);
void ps3_log_shutdown(void);
void ps3_log_flush(void);
void ps3_log_write(Ps3LogLevel level, const char* tag, const char* fmt, ...);
void ps3_log_raw(const char* buf, unsigned len);

void ps3_subsys_set(Ps3Subsys s, Ps3State st, const char* detail);
Ps3State ps3_subsys_get(Ps3Subsys s);
const char* ps3_subsys_short_name(Ps3Subsys s);
const char* ps3_state_short_name(Ps3State st);

const char* ps3_log_last_alert(void);
uint32_t ps3_log_error_count(void);
uint32_t ps3_log_warning_count(void);
const char* ps3_log_path(void);

// Memory diagnostics (uses LV2 memory query if available, fallback otherwise).
uint32_t ps3_mem_total_kb(void);
uint32_t ps3_mem_avail_kb(void);

#define PS3_LOGE(tag, ...) ps3_log_write(PS3_LOG_ERROR,   tag, __VA_ARGS__)
#define PS3_LOGW(tag, ...) ps3_log_write(PS3_LOG_WARNING, tag, __VA_ARGS__)
#define PS3_LOGI(tag, ...) ps3_log_write(PS3_LOG_INFO,    tag, __VA_ARGS__)
#ifdef PS3_DEBUG_LOG
#define PS3_LOGD(tag, ...) ps3_log_write(PS3_LOG_DEBUG,   tag, __VA_ARGS__)
#else
#define PS3_LOGD(tag, ...) do {} while (0)
#endif

#ifdef __cplusplus
}
#endif
