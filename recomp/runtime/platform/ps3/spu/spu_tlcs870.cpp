// Cell SPU 0 (SPE 0) worker: runs the complete 8 MHz Toshiba TLCS-870 I/O MCU
// (32 KB ROM + 2 KB dual-port RAM + CPU state) entirely inside 256 KB Local Store!
#include <spu_intrinsics.h>
#include <spu_mfcio.h>
#include <sys/spu_thread.h>
#include <stdint.h>
#include <string.h>

#include "../spu_io_shared.h"
#include "../../../iomcu/tlcs870.h"

static constexpr uint32_t DMA_TAG = 0;

static SpuIoCtl g_ctl __attribute__((aligned(128)));
static uint8_t  g_rom[0x8000] __attribute__((aligned(128)));
static Tlcs870  g_mcu;

static uint8_t  g_port1 = 0;
static uint8_t  g_port7 = 0;
static uint16_t g_ex_ramaddr = 0;
static uint16_t g_ex_ramaddr_upper = 0;
static uint32_t g_irq_raised = 0;
static uint8_t  g_dpram_dirty = 0;

static inline uint16_t dp_addr() {
    return (uint16_t)((g_ex_ramaddr | (g_ex_ramaddr_upper << 9)) & 0x7FFu);
}

static inline void dma_get(void* ls, uint64_t ea, uint32_t bytes) {
    uint32_t off = 0;
    while (off < bytes) {
        uint32_t chunk = bytes - off;
        if (chunk > 16384u) chunk = 16384u;
        mfc_get((uint8_t*)ls + off, ea + off, chunk, DMA_TAG, 0, 0);
        off += chunk;
    }
    mfc_write_tag_mask(1u << DMA_TAG);
    mfc_read_tag_status_all();
}

static inline void dma_put_fenced(void* ls, uint64_t ea, uint32_t bytes) {
    uint32_t off = 0;
    while (off < bytes) {
        uint32_t chunk = bytes - off;
        if (chunk > 16384u) chunk = 16384u;
        mfc_putf((uint8_t*)ls + off, ea + off, chunk, DMA_TAG, 0, 0);
        off += chunk;
    }
    mfc_write_tag_mask(1u << DMA_TAG);
    mfc_read_tag_status_all();
}

// Direct C port callbacks (zero std::function overhead on SPU!)
extern "C" uint8_t spu_tlcs_port_in(int n) {
    if (n == 0) return g_ctl.dpram[dp_addr()];
    if (n == 3) return g_ctl.ports[(g_port1 & 0xE0) >> 5];
    return 0xFF;
}

extern "C" void spu_tlcs_port_out(int n, uint8_t data) {
    if (n == 0) {
        g_ctl.dpram[dp_addr()] = data;
        g_dpram_dirty = 1;
    } else if (n == 1) {
        g_port1 = data;
    } else if (n == 7) {
        g_ex_ramaddr_upper = (uint16_t)((data & 0x0C) >> 2);
        if (!(data & 0x80) && (g_port7 & 0x80)) g_irq_raised++;
        if (!(data & 0x01) && (g_port7 & 0x01)) g_ex_ramaddr = 0;
        if (!(data & 0x02) && (g_port7 & 0x02)) g_ex_ramaddr = (uint16_t)((g_ex_ramaddr + 1) & 0x1FFu);
        g_port7 = data;
    }
}

int main(uint64_t ctl_ea, uint64_t, uint64_t, uint64_t) {
    uint32_t done_seq = 0;
    spu_write_decrementer(0xFFFFFFFFu);
    for (;;) {
        // Block in hardware until PPU writes signal notification register 1 (zero CPU waste!)
        spu_read_signal1();

        // Pull control header + 2 KB dual-port RAM in one shot (2176 B)
        dma_get(&g_ctl, ctl_ea, sizeof(SpuIoCtl));

        if (g_ctl.cmd == SPU_IO_CMD_QUIT) {
            g_ctl.done = ++done_seq;
            dma_put_fenced(&g_ctl, ctl_ea, 128);
            break;
        } else if (g_ctl.cmd == SPU_IO_CMD_INIT) {
            // Pull 32 KB firmware ROM (chunked 16 KB x 2)
            dma_get(g_rom, g_ctl.rom_ea, sizeof(g_rom));
            g_mcu.load_rom(g_rom, sizeof(g_rom));
            g_mcu.reset();
            g_port1 = g_port7 = 0;
            g_ex_ramaddr = g_ex_ramaddr_upper = 0;
            g_ctl.irq_raised = 0;
            g_ctl.dpram_dirty_out = 0;
            g_ctl.mcu_pc = g_mcu.pc();
            g_ctl.mcu_cycles_lo = (uint32_t)g_mcu.total_cycles();
            g_ctl.cmd = SPU_IO_CMD_IDLE;
            g_ctl.done = ++done_seq;
            dma_put_fenced(&g_ctl, ctl_ea, 128);
        } else if (g_ctl.cmd == SPU_IO_CMD_RUN) {
            const uint32_t t0 = spu_read_decrementer();
            g_irq_raised = 0;
            g_dpram_dirty = 0;
            if (g_ctl.int0_pulse) g_mcu.set_input_line(0, true);
            if (g_ctl.cycles > 0) g_mcu.run((int)g_ctl.cycles);
            if (g_ctl.int0_clear) g_mcu.set_input_line(0, false);
            const uint32_t t1 = spu_read_decrementer();

            // Push modified dpram back if dirty, then header with done++ fenced
            if (g_dpram_dirty) {
                dma_put_fenced(g_ctl.dpram, ctl_ea + 128u, sizeof(g_ctl.dpram));
            }
            g_ctl.irq_raised = g_irq_raised;
            g_ctl.dpram_dirty_out = g_dpram_dirty;
            g_ctl.mcu_pc = g_mcu.pc();
            g_ctl.mcu_cycles_lo = (uint32_t)g_mcu.total_cycles();
            g_ctl.spu_dec_ticks = t0 - t1;
            g_ctl.cmd = SPU_IO_CMD_IDLE;
            g_ctl.done = ++done_seq;
            dma_put_fenced(&g_ctl, ctl_ea, 128);
        }
    }
    spu_thread_exit(0);
    return 0;
}
