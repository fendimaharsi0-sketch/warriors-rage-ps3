#pragma once
#include <stdint.h>

// Shared 128-byte aligned PPU <-> Cell SPU 0 (TLCS-870 I/O MCU) control block.
// Embedded 2 KB dual-port RAM lets SPU 0 run all 134,612 cycles/frame entirely
// inside 256 KB Local Store with just 1 MFC DMA get + 1 MFC DMA put per frame!

#define SPU_IO_CMD_IDLE 0u
#define SPU_IO_CMD_INIT 1u
#define SPU_IO_CMD_RUN  2u
#define SPU_IO_CMD_QUIT 3u

struct __attribute__((aligned(128))) SpuIoCtl {
    uint64_t rom_ea;          // 0x00: EA of 32 KB tmp87ph40an.bin (used on CMD_INIT)
    uint32_t cmd;             // 0x08: SPU_IO_CMD_*
    uint32_t cycles;          // 0x0C: TLCS-870 cycles to execute on CMD_RUN
    uint32_t int0_pulse;      // 0x10: 1 -> assert INT0 rising edge before run
    uint32_t int0_clear;      // 0x14: 1 -> clear INT0 after run
    uint32_t irq_raised;      // 0x18: out: number of MCU->MIPS IRQ (0x20000) edges
    uint32_t done;            // 0x1C: out: incremented when command completes
    uint8_t  ports[8];        // 0x20: in: input_current().port[0..7]
    uint8_t  dpram_dirty_out; // 0x28: out: 1 if SPU modified dpram during run
    uint8_t  pad0[7];         // 0x29..0x2F
    uint32_t mcu_pc;          // 0x30: out: debug PC
    uint32_t mcu_cycles_lo;   // 0x34: out: debug low 32 bits of total cycles
    uint32_t spu_dec_ticks;   // 0x38: out: Cell SPU decrementer ticks (79.8 MHz) for CMD_RUN
    uint8_t  pad1[68];        // 0x3C..0x7F (header = exactly 128 bytes)
    uint8_t  dpram[2048];     // 0x80..0x87F (16-byte aligned, 1 single 2 KB MFC DMA)
};
