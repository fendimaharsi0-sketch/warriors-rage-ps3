#pragma once
#include <stdint.h>

#ifdef __cplusplus
extern "C" {
#endif

// Shared LV2 SPU initialization (idempotent, initializes up to 6 SPE threads).
bool ps3_spu_system_init(void);

// Cell SPU 0 (SPE 0): 8 MHz Toshiba TLCS-870 I/O MCU offload.
bool ps3_spu_io_init(const uint8_t* rom_32k);
bool ps3_spu_io_ready(void);
bool ps3_spu_io_inflight(void);
void ps3_spu_io_start(int cycles, bool int0_pulse, bool int0_clear,
                      const uint8_t* dpram_2k, const uint8_t* ports_8);
uint32_t ps3_spu_io_wait(uint8_t* dpram_2k); // returns irq_raised count
void ps3_spu_io_prof_take(double* wait_ms, double* spu_ms, uint32_t* calls, uint32_t* last_pc);
void ps3_spu_io_shutdown(void);

#ifdef __cplusplus
}
#endif
