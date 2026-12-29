#pragma once
#include <stdint.h>

// Shared 128-byte aligned PPU <-> Cell SPU 1 (32 MHz NEC V53A Sound CPU) control block.
// Events emitted by V53A (DSP register writes + DMA ch3 word writes) are streamed back
// in exact V53 cycle order inside a 1024-entry ring buffer in XDR RAM.

#define SPU_V53_CMD_IDLE  0u
#define SPU_V53_CMD_INIT  1u
#define SPU_V53_CMD_RUN   2u
#define SPU_V53_CMD_START 3u // release from reset/halt (0x55AA)
#define SPU_V53_CMD_STOP  4u // hold in reset/halt (0xAA55)
#define SPU_V53_CMD_QUIT  5u

#define SPU_V53_EV_DSP_W16 1u
#define SPU_V53_EV_DMA_W16 2u
#define SPU_V53_EV_MAX     256u

struct __attribute__((aligned(16))) SpuV53Event {
    uint32_t abs_cycle_lo; // low 32 bits of V53 cycle timestamp (delta computed on PPU)
    uint32_t abs_cycle_hi;
    uint16_t port;
    uint16_t data;
    uint16_t mask;
    uint16_t kind;         // SPU_V53_EV_*
};

struct __attribute__((aligned(128))) SpuV53Ctl {
    uint64_t soundram_ea;      // 0x00: EA of 2 MB g_soundram in XDR RAM
    uint64_t ev_buf_ea;        // 0x08: EA of SpuV53Event[SPU_V53_EV_MAX]
    uint64_t base_time;        // 0x10: in/out V53 global cycle base
    uint64_t target_time;      // 0x18: in: run until global cycle >= target_time
    uint64_t next_drq_mc;      // 0x20: in/out DRQ millicycle timer
    uint32_t cmd;              // 0x28: SPU_V53_CMD_*
    uint32_t done;             // 0x2C: out: incremented when cmd finishes/yields
    uint32_t more;             // 0x30: out: 1 if yielded early (ev_buf full), call RUN again
    uint32_t ev_count;         // 0x34: out: number of events written to ev_buf
    uint16_t main_latch[2];    // 0x38: in: main CPU -> sound CPU latches
    uint16_t sound_latch[2];   // 0x3C: out: sound CPU -> main CPU latches
    uint16_t dsp_regs[8];      // 0x40: in: cached DSP io_read(0..0xE) mirror
    uint8_t  irq5_assert;      // 0x50: in: 1 -> assert IRQ5 before running
    uint8_t  irq5_ack;         // 0x51: out: 1 if V53 acked IRQ5 (comms 0xA write)
    uint8_t  dma_running;      // 0x52: in: g_dsp.dma_running()
    uint8_t  ram_dirty_in;     // 0x53: in: 1 -> invalidate MFC cache (MIPS wrote sound RAM)
    uint8_t  running;          // 0x54: out: V53 running flag
    uint8_t  pad0[3];
    uint16_t dbg_cs;           // 0x58: out: debug CS
    uint16_t dbg_ip;           // 0x5A: out: debug IP
    uint32_t dbg_dma_words;    // 0x5C: out: DMA words pushed this call
    uint32_t dbg_keyons;       // 0x60: out: key-ons seen this call
    uint32_t dbg_misses;       // 0x64: out: MFC cache misses this call
    uint8_t  pad1[24];         // 0x68..0x7F (total = exactly 128 bytes)
};
