#pragma once
#include <stdint.h>

#ifdef __cplusplus
extern "C" {
#endif

// Dual-thread Cell PPU worker (runs sound_run() + io_board_run() on PPU SMT Thread 1
// concurrently with video_frame() on PPU Thread 0 — 100% deterministic & race-free).
void ps3_async_init(void);
void ps3_async_start(uint64_t target_tick);
void ps3_async_wait(void);
void ps3_async_shutdown(void);
bool ps3_async_active(void);
bool ps3_async_is_worker(void);
void ps3_async_prof_take(double* io_ms, double* sn_ms);

#ifdef __cplusplus
}
#endif
