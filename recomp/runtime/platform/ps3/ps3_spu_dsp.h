#pragma once
#include <stdint.h>
#include "spu_dsp_shared.h"

#ifdef __cplusplus
extern "C" {
#endif

// Cell SPU 1 (SPE 1): Autonomous Asynchronous L7A1045 DSP-A.
bool ps3_spu_dsp_init(const uint8_t* ram_128k, const uint8_t* rom_ptr, uint32_t rom_size);
bool ps3_spu_dsp_ready(void);
void ps3_spu_dsp_wait(int32_t* out_stereo, uint32_t* out_samples, uint32_t* misses_out);
void ps3_spu_dsp_submit(uint32_t total_samples, const SpuDspEvent* events,
                        uint32_t ev_count, uint32_t ram_gen);
void ps3_spu_dsp_shutdown(void);

#ifdef __cplusplus
}
#endif
