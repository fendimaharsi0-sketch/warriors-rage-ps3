#pragma once
#include <stdint.h>
#include "spu_v53_shared.h"

#ifdef __cplusplus
extern "C" {
#endif

// Cell SPU 1 (SPE 1): 32 MHz NEC V53A Sound CPU offload.
bool ps3_spu_v53_init(uint8_t* soundram_2mb);
bool ps3_spu_v53_ready(void);
void ps3_spu_v53_mark_ram_dirty(void);
void ps3_spu_v53_set_running(bool on, uint64_t base_time);
void ps3_spu_v53_run(uint64_t* base_time, uint64_t target_time, uint64_t* next_drq_mc,
                     const uint16_t main_latch[2], uint16_t sound_latch[2],
                     const uint16_t dsp_regs[8], bool irq5_assert, bool* irq5_ack,
                     bool dma_running, SpuV53Event* out_ev, uint32_t* out_ev_count,
                     bool* out_more, uint16_t* out_cs, uint16_t* out_ip,
                     uint32_t* out_dma_words, uint32_t* out_keyons, uint32_t* out_misses);
void ps3_spu_v53_shutdown(void);

#ifdef __cplusplus
}
#endif
