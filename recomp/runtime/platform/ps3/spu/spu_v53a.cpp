// Cell SPU 1 (SPE 1) worker: runs the 32 MHz NEC V53A Sound CPU entirely off the PPU!
// Uses a fast direct-mapped MFC software cache (32 x 2 KB = 64 KB) over 2 MB g_soundram
// in XDR RAM, and streams cycle-timestamped DSP register writes & DMA words back to PPU.
#include <spu_intrinsics.h>
#include <spu_mfcio.h>
#include <stdint.h>
#include <string.h>

#include "../spu_v53_shared.h"
#include "../../../audiocpu/v53a.h"

static constexpr uint32_t DMA_TAG = 0;
static constexpr uint64_t DRQ_PERIOD_MILLICYCLES = 60469ull;
static constexpr uint32_t SOUND_RAM_MASK = 0x1FFFFFu;

// Direct-mapped 16 x 1 KB = 16 KB MFC cache (safe stack margin inside 256 KB LS!)
static constexpr uint32_t PAGE_SHIFT = 10;          // 1024 bytes per page
static constexpr uint32_t PAGE_SIZE  = 1u << PAGE_SHIFT;
static constexpr uint32_t PAGE_MASK  = PAGE_SIZE - 1u;
static constexpr uint32_t NUM_PAGES  = 16;          // 16 KB total
static constexpr uint32_t SLOT_MASK  = NUM_PAGES - 1u;
static constexpr uint32_t TAG_INVALID = 0xFFFFFFFFu;

static SpuV53Ctl   g_ctl __attribute__((aligned(128)));
static uint8_t     g_cache[NUM_PAGES][PAGE_SIZE] __attribute__((aligned(128)));
static uint32_t    g_tag[NUM_PAGES];
static uint8_t     g_dirty[NUM_PAGES];

static SpuV53Event g_ev[SPU_V53_EV_MAX] __attribute__((aligned(128)));
static uint32_t    g_ev_count = 0;
static uint32_t    g_dma_words = 0;
static uint32_t    g_keyons = 0;
static uint32_t    g_misses = 0;
static uint8_t     g_bank[16];
static uint64_t    g_run_base_time = 0;
static uint64_t    g_run_base_cpu = 0;
static uint8_t     g_running = 0;
static uint8_t     g_irq5_ack = 0;
static uint8_t     g_ev_full = 0;

static v53::V53A   g_cpu(32000000);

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

static inline void cache_invalidate_all() {
    for (uint32_t i = 0; i < NUM_PAGES; i++) {
        g_tag[i] = TAG_INVALID;
        g_dirty[i] = 0;
    }
}

static inline void cache_flush_all() {
    uint8_t any = 0;
    for (uint32_t i = 0; i < NUM_PAGES; i++) {
        if (g_dirty[i] && g_tag[i] != TAG_INVALID) {
            mfc_putf(g_cache[i], g_ctl.soundram_ea + ((uint64_t)g_tag[i] << PAGE_SHIFT), PAGE_SIZE, DMA_TAG, 0, 0);
            g_dirty[i] = 0;
            any = 1;
        }
    }
    if (any) {
        mfc_write_tag_mask(1u << DMA_TAG);
        mfc_read_tag_status_all();
    }
}

static uint8_t* cache_get_page(uint32_t page) {
    uint32_t slot = page & SLOT_MASK;
    if (__builtin_expect(g_tag[slot] != page, 0)) {
        g_misses++;
        if (g_dirty[slot] && g_tag[slot] != TAG_INVALID) {
            mfc_putf(g_cache[slot], g_ctl.soundram_ea + ((uint64_t)g_tag[slot] << PAGE_SHIFT), PAGE_SIZE, DMA_TAG, 0, 0);
            mfc_write_tag_mask(1u << DMA_TAG);
            mfc_read_tag_status_all();
            g_dirty[slot] = 0;
        }
        mfc_get(g_cache[slot], g_ctl.soundram_ea + ((uint64_t)page << PAGE_SHIFT), PAGE_SIZE, DMA_TAG, 0, 0);
        mfc_write_tag_mask(1u << DMA_TAG);
        mfc_read_tag_status_all();
        g_tag[slot] = page;
    }
    return g_cache[slot];
}

static inline uint32_t soundram_offset(uint32_t addr) {
    addr &= 0xFFFFFu;
    return (((uint32_t)g_bank[addr >> 16] << 16) | (addr & 0xFFFFu)) & SOUND_RAM_MASK;
}

static inline uint64_t now_cycles() {
    return g_run_base_time + (g_cpu.total_cycles() - g_run_base_cpu);
}

static inline void push_event(uint16_t kind, uint16_t port, uint16_t data, uint16_t mask) {
    if (g_ev_count < SPU_V53_EV_MAX) {
        uint64_t t = now_cycles();
        SpuV53Event& e = g_ev[g_ev_count++];
        e.abs_cycle_lo = (uint32_t)t;
        e.abs_cycle_hi = (uint32_t)(t >> 32);
        e.port = port;
        e.data = data;
        e.mask = mask;
        e.kind = kind;
    }
    if (g_ev_count >= SPU_V53_EV_MAX) g_ev_full = 1;
}

extern "C" {

uint8_t spu_v53_mem_rb(uint32_t addr) {
    uint32_t off = soundram_offset(addr);
    uint8_t* p = cache_get_page(off >> PAGE_SHIFT);
    return p[off & PAGE_MASK];
}

void spu_v53_mem_wb(uint32_t addr, uint8_t data) {
    uint32_t off = soundram_offset(addr);
    uint32_t page = off >> PAGE_SHIFT;
    uint8_t* p = cache_get_page(page);
    p[off & PAGE_MASK] = data;
    g_dirty[page & SLOT_MASK] = 1;
}

uint16_t spu_v53_mem_rw(uint32_t addr) {
    uint32_t off = soundram_offset(addr);
    uint32_t lo = off & PAGE_MASK;
    uint8_t* p = cache_get_page(off >> PAGE_SHIFT);
    if (__builtin_expect(lo < PAGE_SIZE - 1u, 1)) {
        return (uint16_t)(p[lo] | (p[lo + 1] << 8));
    }
    return (uint16_t)(p[lo] | (spu_v53_mem_rb(addr + 1) << 8));
}

void spu_v53_mem_ww(uint32_t addr, uint16_t data) {
    uint32_t off = soundram_offset(addr);
    uint32_t page = off >> PAGE_SHIFT;
    uint32_t lo = off & PAGE_MASK;
    uint8_t* p = cache_get_page(page);
    if (__builtin_expect(lo < PAGE_SIZE - 1u, 1)) {
        p[lo] = (uint8_t)data;
        p[lo + 1] = (uint8_t)(data >> 8);
        g_dirty[page & SLOT_MASK] = 1;
        return;
    }
    p[lo] = (uint8_t)data;
    g_dirty[page & SLOT_MASK] = 1;
    spu_v53_mem_wb(addr + 1, (uint8_t)(data >> 8));
}

static void handle_io_w16(uint16_t port, uint16_t data, uint16_t mask) {
    if (port < 0x10u) {
        if ((port & 0xEu) == 0x8u && (data & 0x100u)) g_keyons++;
        push_event(SPU_V53_EV_DSP_W16, port, data, mask);
        // Yield on DSP control register write so PPU updates dma_running / dsp_regs immediately!
        if ((port & 0xEu) == 0x8u && (data & 0x40u)) g_ev_full = 1;
    } else if (port >= 0x100u && port < 0x110u) {
        uint16_t o = port & 0xEu;
        if (o == 0x0u) g_ctl.sound_latch[0] = data;
        else if (o == 0x2u) g_ctl.sound_latch[1] = data;
        else if (o == 0xAu) { g_cpu.set_input_line(v53::V53A::LINE_IRQ5, false); g_irq5_ack = 1; }
    } else if (port >= 0x200u && port < 0x220u) {
        g_bank[(port >> 1) & 0xFu] = (uint8_t)(data & 0x1Fu);
    }
}

static uint16_t handle_io_r16(uint16_t port) {
    if (port < 0x10u) return g_ctl.dsp_regs[(port >> 1) & 7u];
    if (port >= 0x100u && port < 0x110u) {
        uint16_t o = port & 0xEu;
        if (o == 0x0u) return g_ctl.sound_latch[0];
        if (o == 0x2u) return g_ctl.sound_latch[1];
        if (o == 0x4u) return g_ctl.main_latch[0];
        if (o == 0x6u) return g_ctl.main_latch[1];
    }
    return 0;
}

uint8_t  spu_v53_io_r8(uint16_t p)  { uint16_t w = handle_io_r16(p & ~1u); return (uint8_t)((p & 1u) ? (w >> 8) : w); }
void     spu_v53_io_w8(uint16_t p, uint8_t v) { handle_io_w16(p & ~1u, (p & 1u) ? (uint16_t)(v << 8) : v, (p & 1u) ? 0xFF00u : 0x00FFu); }
uint16_t spu_v53_io_r16(uint16_t p) { return handle_io_r16(p); }
void     spu_v53_io_w16(uint16_t p, uint16_t v) { handle_io_w16(p, v, 0xFFFFu); }

uint8_t  spu_v53_dma_mem_r8(uint32_t a) { return spu_v53_mem_rb(a); }
uint16_t spu_v53_dma_mem_r16(uint32_t off) { return spu_v53_mem_rw(off << 1); }
void     spu_v53_dma_mem_w16(uint32_t off, uint16_t d) { spu_v53_mem_ww(off << 1, d); }
uint16_t spu_v53_dma_io_r16(int, uint32_t) { return 0; }
void     spu_v53_dma_io_w16(int ch, uint32_t, uint16_t v) {
    if (ch == 3) {
        g_dma_words++;
        push_event(SPU_V53_EV_DMA_W16, 0, v, 0xFFFFu);
    }
}
void spu_v53_dma_hreq(int) { g_cpu.hack_w(1); }
void spu_v53_tout(int timer, int state) {
    if (timer == 2) g_cpu.set_input_line(v53::V53A::LINE_IRQ2, state != 0);
}

} // extern "C"

int main(uint64_t ctl_ea, uint64_t, uint64_t, uint64_t) {
    uint32_t done_seq = 0;
    cache_invalidate_all();

    for (;;) {
        spu_read_signal1();
        dma_get(&g_ctl, ctl_ea, sizeof(SpuV53Ctl));

        if (g_ctl.cmd == SPU_V53_CMD_QUIT) {
            cache_flush_all();
            g_ctl.done = ++done_seq;
            dma_put_fenced(&g_ctl, ctl_ea, 128);
            break;
        } else if (g_ctl.cmd == SPU_V53_CMD_INIT) {
            for (int i = 0; i < 16; i++) g_bank[i] = 0x1Fu;
            cache_invalidate_all();
            g_cpu.reset();
            g_cpu.set_halt_line(true);
            g_cpu.set_reset_line(true);
            g_running = 0;
            g_run_base_time = 0;
            g_run_base_cpu = g_cpu.total_cycles();
            g_ctl.sound_latch[0] = g_ctl.sound_latch[1] = 0;
            g_ctl.running = 0;
            g_ctl.more = 0;
            g_ctl.ev_count = 0;
            g_ctl.cmd = SPU_V53_CMD_IDLE;
            g_ctl.done = ++done_seq;
            dma_put_fenced(&g_ctl, ctl_ea, 128);
        } else if (g_ctl.cmd == SPU_V53_CMD_START) {
            if (!g_running) {
                cache_invalidate_all();
                g_cpu.set_halt_line(false);
                g_cpu.set_reset_line(false);
                g_run_base_time = g_ctl.base_time;
                g_run_base_cpu = g_cpu.total_cycles();
                g_running = 1;
            }
            g_ctl.running = g_running;
            g_ctl.more = 0;
            g_ctl.ev_count = 0;
            g_ctl.cmd = SPU_V53_CMD_IDLE;
            g_ctl.done = ++done_seq;
            dma_put_fenced(&g_ctl, ctl_ea, 128);
        } else if (g_ctl.cmd == SPU_V53_CMD_STOP) {
            if (g_running) {
                g_ctl.base_time = now_cycles();
                g_cpu.set_halt_line(true);
                g_cpu.set_reset_line(true);
                g_running = 0;
            }
            cache_flush_all();
            g_ctl.running = 0;
            g_ctl.more = 0;
            g_ctl.ev_count = 0;
            g_ctl.cmd = SPU_V53_CMD_IDLE;
            g_ctl.done = ++done_seq;
            dma_put_fenced(&g_ctl, ctl_ea, 128);
        } else if (g_ctl.cmd == SPU_V53_CMD_RUN) {
            if (g_ctl.ram_dirty_in) cache_invalidate_all();
            if (g_ctl.irq5_assert && g_running) g_cpu.set_input_line(v53::V53A::LINE_IRQ5, true);
            g_ev_count = 0;
            g_dma_words = 0;
            g_keyons = 0;
            g_misses = 0;
            g_irq5_ack = 0;
            g_ev_full = 0;

            if (g_running) {
                while (now_cycles() < g_ctl.target_time && !g_ev_full) {
                    uint64_t rem = g_ctl.target_time - now_cycles();
                    uint64_t step = (rem < 2048ull) ? rem : 2048ull;
                    if (g_ctl.dma_running) {
                        uint64_t now_m = now_cycles() * 1000ull;
                        if (g_ctl.next_drq_mc <= now_m) {
                            g_cpu.dreq(3, true);
                            uint64_t nxt = g_ctl.next_drq_mc + DRQ_PERIOD_MILLICYCLES;
                            g_ctl.next_drq_mc = (nxt > now_m) ? nxt : now_m;
                        }
                        uint64_t dstep = (g_ctl.next_drq_mc - now_m + 999ull) / 1000ull;
                        if (dstep < step) step = dstep;
                        if (step == 0) step = 1;
                    }
                    g_cpu.run((int)step);
                }
                g_ctl.base_time = now_cycles();
            }

            // Flush any modified sound RAM pages back to XDR RAM
            cache_flush_all();

            // Stream collected DSP/DMA events back to XDR RAM
            if (g_ev_count > 0) {
                uint32_t bytes = g_ev_count * (uint32_t)sizeof(SpuV53Event);
                dma_put_fenced(g_ev, g_ctl.ev_buf_ea, bytes);
            }

            g_ctl.ev_count = g_ev_count;
            g_ctl.more = (g_running && g_ev_full && g_ctl.base_time < g_ctl.target_time) ? 1u : 0u;
            g_ctl.irq5_ack = g_irq5_ack;
            g_ctl.running = g_running;
            g_ctl.dbg_cs = g_cpu.cs();
            g_ctl.dbg_ip = g_cpu.ip();
            g_ctl.dbg_dma_words = g_dma_words;
            g_ctl.dbg_keyons = g_keyons;
            g_ctl.dbg_misses = g_misses;
            g_ctl.cmd = SPU_V53_CMD_IDLE;
            g_ctl.done = ++done_seq;
            dma_put_fenced(&g_ctl, ctl_ea, 128);
        }
    }
    return 0;
}
