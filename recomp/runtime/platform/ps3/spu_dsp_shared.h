#pragma once
#include <stdint.h>

// Shared 128-byte aligned PPU <-> Cell SPU 1 (Autonomous Async L7A1045 DSP).
// Instead of ~394 synchronous SPU calls/frame (1.88 samples/call), PPU queues all
// timestamped io_write events and submits ONE asynchronous batch per frame!
// SPU 1 renders all ~742 stereo samples completely in parallel with PPU Thread 0/1.

#define SPU_DSP_CMD_IDLE  0u
#define SPU_DSP_CMD_INIT  1u
#define SPU_DSP_CMD_BATCH 2u
#define SPU_DSP_CMD_QUIT  3u

#define SPU_DSP_NUM_VOICES  32
#define SPU_DSP_MAX_SAMPLES 1024
#define SPU_DSP_MAX_EVENTS  1536

struct __attribute__((aligned(8))) SpuDspEvent {
    uint16_t sample_off; // sample index inside this batch (0..total_samples)
    uint16_t port;       // L7A1045 I/O port offset (0x0..0xE)
    uint16_t data;
    uint16_t mask;
};

struct __attribute__((aligned(128))) SpuDspCtl {
    uint64_t ram_ea;        // 0x00: EA of 128 KB m_ram (16B aligned)
    uint64_t rom_ea;        // 0x08: EA of 16 MB m_rom (16B aligned)
    uint64_t ev_ea;         // 0x10: EA of SpuDspEvent[ev_count] (16B aligned)
    uint64_t out_ea;        // 0x18: EA of int32_t out[total_samples*2] (16B aligned)
    uint32_t cmd;           // 0x20: SPU_DSP_CMD_*
    uint32_t done;          // 0x24: out: incremented when cmd completes
    uint32_t total_samples; // 0x28: stereo frames to render (0..1024)
    uint32_t ev_count;      // 0x2C: number of SpuDspEvent entries at ev_ea
    uint32_t ram_gen;       // 0x30: incremented whenever m_ram was written on PPU
    uint32_t rom_size;      // 0x34: size of m_rom in bytes (16 MB)
    uint32_t rom_misses;    // 0x38: out: 512 B ROM line fetches this batch
    uint32_t active_voices; // 0x3C: out: active voices at end of batch
    uint8_t  pad0[64];      // 0x40..0x7F (exactly 128 bytes)
};
