// Cell SPU 1 (SPE 1) worker: Autonomous Asynchronous L7A1045 L6028 DSP-A!
// Receives an entire frame of timestamped io_write events + total_samples in ONE
// asynchronous batch, replays every register write at its exact sample index, and
// renders 32 voices with native SPU float Chamberlin filter + 2-tap linear interp.
// Local Store: ~8 KB code + 128 KB RAM + 16 KB ROM cache + 12 KB ev + 8 KB out + 6 KB regs = ~178 / 256 KB.
#include <spu_intrinsics.h>
#include <spu_mfcio.h>
#include <sys/spu_thread.h>
#include <stdint.h>
#include <string.h>

#include "../spu_dsp_shared.h"

static constexpr uint32_t DMA_TAG = 0;
static constexpr uint32_t RAM_SIZE = 0x20000u;
static constexpr uint32_t ROM_LINE_SIZE = 512u;
static constexpr uint32_t ROM_LINE_MASK = ~(ROM_LINE_SIZE - 1u);

static constexpr int L6028_Start = 0, L6028_End = 1, L6028_Loop_Start = 2, L6028_Volume_Env = 3,
                     L6028_Volume_Env_Target = 4, L6028_Filter_Env = 5, L6028_Filter_Env_Target = 6,
                     L6028_Mixer_Params = 7;
static constexpr int CONTROL_KEY_ON = 8;

struct Voice {
    uint32_t loop_start, start, end, step, pos, frac;
    uint32_t env_pos, flt_pos;
    uint16_t l_volume, r_volume, env_volume, env_target, env_step;
    uint16_t flt_freq, flt_target, flt_step;
    uint8_t  flt_resonance, sample_type;
    float    fb, fl;
};

static SpuDspCtl   g_ctl __attribute__((aligned(128)));
static uint8_t     g_ram[RAM_SIZE] __attribute__((aligned(128)));
static uint8_t     g_rom_cache[SPU_DSP_NUM_VOICES][ROM_LINE_SIZE] __attribute__((aligned(128)));
static uint32_t    g_rom_tag[SPU_DSP_NUM_VOICES];
static SpuDspEvent g_ev[SPU_DSP_MAX_EVENTS] __attribute__((aligned(128)));
static int32_t     g_out[SPU_DSP_MAX_SAMPLES * 2] __attribute__((aligned(128)));

static Voice       g_voice[SPU_DSP_NUM_VOICES];
static uint64_t    g_regs[16][SPU_DSP_NUM_VOICES];
static uint32_t    g_key = 0;
static uint16_t    g_control = 0;
static uint8_t     g_cur_channel = 0;
static uint8_t     g_cur_register = 0;
static uint32_t    g_synced_ram_gen = 0xFFFFFFFFu;
static uint32_t    g_rom_misses = 0;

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

static void reset_dsp() {
    memset(g_voice, 0, sizeof(g_voice));
    memset(g_regs, 0, sizeof(g_regs));
    g_key = 0;
    g_control = 0;
    g_cur_channel = 0;
    g_cur_register = 0;
    g_synced_ram_gen = 0xFFFFFFFFu;
    for (int i = 0; i < SPU_DSP_NUM_VOICES; i++) g_rom_tag[i] = 0xFFFFFFFFu;
}

static void recalc_loop_start(Voice* vptr) {
    if ((g_regs[L6028_End][g_cur_channel] >> (8 + 32)) & 1) {
        const uint32_t length = vptr->end - vptr->start;
        vptr->loop_start = (uint32_t)((g_regs[L6028_Loop_Start][g_cur_channel] & 0xfffff000ULL) >> 12);
        vptr->loop_start |= (uint32_t)((g_regs[L6028_Loop_Start][g_cur_channel] & 0x000fULL) << 20);
        vptr->loop_start = vptr->end - vptr->loop_start;
        if (vptr->loop_start > length) vptr->loop_start = length;
    } else {
        const uint32_t multiplier = (uint32_t)((((g_regs[L6028_Loop_Start][g_cur_channel] & 0xffff0000ULL) >> 16) ^ 0xffffULL) + 1ULL);
        const uint32_t base = (uint32_t)(g_regs[L6028_Loop_Start][g_cur_channel] & 0xffffULL);
        vptr->loop_start = (base * multiplier) >> 12;
    }
}

static void apply_io_write(uint32_t offset, uint16_t data, uint16_t mem_mask) {
    switch (offset & 0xEu) {
    case 0x0:
        if (mem_mask & 0x00FFu) g_cur_channel = (uint8_t)(data & 0x1Fu);
        if (mem_mask & 0xFF00u) g_cur_register = (uint8_t)((data >> 8) & 0x0Fu);
        break;
    case 0x2: case 0x4: case 0x6: {
        int off = (int)((offset & 0xEu) - 2) / 2;
        Voice* const vptr = &g_voice[g_cur_channel];
        static const uint64_t om[3] = {0xFFFFFFFF0000ULL, 0xFFFF0000FFFFULL, 0x0000FFFFFFFFULL};
        uint64_t& r = g_regs[g_cur_register][g_cur_channel];
        r = (r & om[off]) | ((uint64_t)data << (off * 16));
        switch (g_cur_register) {
        case L6028_Start:
            vptr->start = (uint32_t)((r >> 12) & 0x00FFFFFFULL);
            vptr->sample_type = (uint8_t)((r >> 36) & 0xFULL);
            vptr->pos = 0; vptr->frac = 0; vptr->env_pos = 0;
            vptr->flt_pos = 0; vptr->fl = vptr->fb = 0.0f;
            if (off == 2) g_regs[L6028_Loop_Start][g_cur_channel] = 0;
            break;
        case L6028_End:
            vptr->end = (uint32_t)((r >> 12) & 0x00FFFFF0ULL);
            vptr->step = (uint32_t)(g_regs[1][g_cur_channel] & 0xFFFFULL);
            if (off == 2) recalc_loop_start(vptr);
            break;
        case L6028_Loop_Start:
            recalc_loop_start(vptr);
            break;
        case L6028_Volume_Env:
            vptr->env_volume = (uint16_t)((r & 0xFFFF0000ULL) >> 16);
            vptr->env_pos = 0;
            if (off == 0 && data == 0) g_key &= ~(1u << g_cur_channel);
            break;
        case L6028_Volume_Env_Target:
            vptr->env_target = (uint16_t)((r & 0xFFFF0000ULL) >> 16);
            vptr->env_step = (uint16_t)(r & 0xFFFFULL);
            break;
        case L6028_Filter_Env:
            if (vptr->flt_pos == 0) vptr->flt_freq = (uint16_t)((r & 0xFFFF0000ULL) >> 16);
            break;
        case L6028_Filter_Env_Target:
            vptr->flt_target = (uint16_t)((r & 0xFFF00000ULL) >> 16);
            vptr->flt_resonance = (uint8_t)((r & 0x000F0000ULL) >> 16);
            vptr->flt_step = (uint16_t)(g_regs[6][g_cur_channel] & 0xFFFFULL);
            break;
        case L6028_Mixer_Params:
            vptr->r_volume = (uint16_t)(r & 0xFFULL);
            vptr->l_volume = (uint16_t)((r >> 8) & 0xFFULL);
            break;
        }
        break;
    }
    case 0x8:
        g_control = data;
        if ((data >> CONTROL_KEY_ON) & 1) {
            Voice* const vptr = &g_voice[g_cur_channel];
            vptr->frac = 0; vptr->pos = 0; vptr->flt_pos = 0;
            vptr->fl = vptr->fb = 0.0f; vptr->env_pos = 0;
            g_key |= 1u << g_cur_channel;
            recalc_loop_start(vptr);
        }
        break;
    case 0xC:
        g_regs[g_cur_register][g_cur_channel] = 0;
        break;
    }
}

static inline uint8_t rom_byte_v(int vi, uint32_t addr) {
    addr &= 0x1FFFFFFu;
    if (addr >= g_ctl.rom_size) return 0;
    uint32_t tag = addr & ROM_LINE_MASK;
    if (__builtin_expect(g_rom_tag[vi] != tag, 0)) {
        mfc_get(g_rom_cache[vi], g_ctl.rom_ea + tag, ROM_LINE_SIZE, DMA_TAG, 0, 0);
        mfc_write_tag_mask(1u << DMA_TAG);
        mfc_read_tag_status_all();
        g_rom_tag[vi] = tag;
        g_rom_misses++;
    }
    return g_rom_cache[vi][addr & (ROM_LINE_SIZE - 1u)];
}

static inline int32_t read_sample_v(int vi, uint8_t sample_type, uint32_t address) {
    if (sample_type == 0) {
        uint32_t a = (address << 1) & 0x1FFFFFFu;
        if (a + 1u >= RAM_SIZE) return 0;
        return (int16_t)(g_ram[a] | ((uint32_t)g_ram[a + 1u] << 8));
    }
    const uint8_t data = rom_byte_v(vi, address);
    const int32_t mantissa = (data >> 2) - ((data & 0x80u) ? 0x40 : 0);
    return mantissa * (1 << (4 + 2 * (~data & 3u)));
}

static inline int32_t interpolated_sample_v(int vi, const Voice* v, uint32_t address, uint32_t frac) {
    if (v->sample_type > 1) return 0;
    const int32_t sample = read_sample_v(vi, v->sample_type, address);
    if (!frac) return sample;
    const uint32_t loop_length = v->loop_start;
    const bool valid_loop = (v->end > v->start) && loop_length && (loop_length <= v->end - v->start);
    if (address < v->start || address >= v->end || (!valid_loop && (v->end - address <= 1u))) return sample;
    uint32_t next_addr = address + 1u;
    if (next_addr == v->end) next_addr = v->end - loop_length;
    const int32_t next = read_sample_v(vi, v->sample_type, next_addr);
    return sample + (int32_t)(((int32_t)(next - sample) * (int32_t)frac) >> 12);
}

static void render_span(uint32_t start_s, uint32_t count) {
    if (count == 0 || g_key == 0) return;
    static constexpr float INV_32768 = 1.0f / 32768.0f;
    static constexpr float INV_16M   = 1.0f / 16777216.0f;
    int32_t* out = g_out + start_s * 2u;

    for (int i = 0; i < SPU_DSP_NUM_VOICES; i++) {
        if (!(g_key & (1u << i))) continue;
        Voice* v = &g_voice[i];
        const uint32_t start = v->start;
        const uint32_t end = v->end;
        const uint32_t step = v->step;
        uint32_t pos = v->pos;
        uint32_t frac = v->frac;
        uint32_t env_pos = v->env_pos;
        uint16_t env_vol = v->env_volume;
        const uint16_t env_tgt = v->env_target;
        const uint16_t env_step = v->env_step;
        uint32_t flt_pos = v->flt_pos;
        uint16_t flt_freq = v->flt_freq;
        const uint16_t flt_tgt = v->flt_target;
        const uint16_t flt_step = v->flt_step;

        if ((env_vol == 0 && env_step == 0) || (v->l_volume == 0 && v->r_volume == 0)) {
            uint32_t tot_frac = frac + step * count;
            pos += tot_frac >> 12;
            frac = tot_frac & 0xFFFu;
            if ((end > start) && ((start + pos) >= end) && v->loop_start) {
                pos = (end - start) - v->loop_start;
            }
            v->pos = pos;
            v->frac = frac;
            continue;
        }

        const float flt_res = (float)v->flt_resonance * (1.0f / 16.0f);
        const float lv = (float)v->l_volume;
        const float rv = (float)v->r_volume;
        float fb = v->fb;
        float fl = v->fl;

        for (uint32_t j = 0; j < count; j++) {
            pos += frac >> 12;
            frac &= 0xFFFu;
            if ((end > start) && ((start + pos) >= end)) {
                pos = (end - start) - v->loop_start;
            }
            const int32_t sample = interpolated_sample_v(i, v, start + pos, frac);
            frac += step;

            if (env_step) {
                env_pos += env_step;
                const uint32_t steps = env_pos >> 8;
                if (steps > 0) {
                    if (env_vol < env_tgt) {
                        uint32_t d = (uint32_t)(env_tgt - env_vol);
                        env_vol = (uint16_t)(env_vol + (steps < d ? steps : d));
                    } else if (env_vol > env_tgt) {
                        uint32_t d = (uint32_t)(env_vol - env_tgt);
                        env_vol = (uint16_t)(env_vol - (steps < d ? steps : d));
                    }
                    env_pos &= 0xFFu;
                }
            }
            if (flt_step) {
                flt_pos += flt_step;
                const uint32_t fsteps = flt_pos >> 8;
                if (fsteps > 0) {
                    if (flt_freq < flt_tgt) {
                        uint32_t d = (uint32_t)(flt_tgt - flt_freq);
                        flt_freq = (uint16_t)(flt_freq + (fsteps < d ? fsteps : d));
                    } else if (flt_freq > flt_tgt) {
                        uint32_t d = (uint32_t)(flt_freq - flt_tgt);
                        flt_freq = (uint16_t)(flt_freq - (fsteps < d ? fsteps : d));
                    }
                    flt_pos &= 0xFFu;
                }
            }

            const float ff = (float)flt_freq * INV_32768;
            const float h = (float)sample - fl - fb + (flt_res * fb);
            fb += ff * h;
            fl += ff * fb;
            const float gain = (float)env_vol * INV_16M;
            out[j * 2u + 0u] += (int32_t)(fl * lv * gain);
            out[j * 2u + 1u] += (int32_t)(fl * rv * gain);
        }

        v->pos = pos;
        v->frac = frac;
        v->env_pos = env_pos;
        v->env_volume = env_vol;
        v->flt_pos = flt_pos;
        v->flt_freq = flt_freq;
        v->fb = fb;
        v->fl = fl;
    }
}

int main(uint64_t ctl_ea, uint64_t, uint64_t, uint64_t) {
    uint32_t done_seq = 0;
    reset_dsp();

    for (;;) {
        spu_read_signal1();
        dma_get(&g_ctl, ctl_ea, 128u);

        if (g_ctl.cmd == SPU_DSP_CMD_QUIT) {
            g_ctl.cmd = SPU_DSP_CMD_IDLE;
            g_ctl.done = ++done_seq;
            dma_put_fenced(&g_ctl, ctl_ea, 128u);
            break;
        } else if (g_ctl.cmd == SPU_DSP_CMD_INIT) {
            reset_dsp();
            g_ctl.rom_misses = 0;
            g_ctl.active_voices = 0;
            g_ctl.cmd = SPU_DSP_CMD_IDLE;
            g_ctl.done = ++done_seq;
            dma_put_fenced(&g_ctl, ctl_ea, 128u);
        } else if (g_ctl.cmd == SPU_DSP_CMD_BATCH) {
            g_rom_misses = 0;
            uint32_t total = g_ctl.total_samples;
            if (total > SPU_DSP_MAX_SAMPLES) total = SPU_DSP_MAX_SAMPLES;
            uint32_t evn = g_ctl.ev_count;
            if (evn > SPU_DSP_MAX_EVENTS) evn = SPU_DSP_MAX_EVENTS;

            if (g_ctl.ram_gen != g_synced_ram_gen) {
                dma_get(g_ram, g_ctl.ram_ea, RAM_SIZE);
                g_synced_ram_gen = g_ctl.ram_gen;
            }
            if (evn > 0) {
                uint32_t ev_bytes = ((evn * (uint32_t)sizeof(SpuDspEvent)) + 15u) & ~15u;
                dma_get(g_ev, g_ctl.ev_ea, ev_bytes);
            }
            if (total > 0) {
                memset(g_out, 0, total * 2u * sizeof(int32_t));
            }

            uint32_t cur = 0;
            for (uint32_t e = 0; e < evn; e++) {
                uint32_t target = g_ev[e].sample_off;
                if (target > total) target = total;
                if (target > cur) {
                    render_span(cur, target - cur);
                    cur = target;
                }
                apply_io_write(g_ev[e].port, g_ev[e].data, g_ev[e].mask);
            }
            if (total > cur) {
                render_span(cur, total - cur);
            }

            if (total > 0) {
                uint32_t out_bytes = ((total * 8u) + 15u) & ~15u;
                dma_put_fenced(g_out, g_ctl.out_ea, out_bytes);
            }
            uint32_t act = 0;
            for (int i = 0; i < SPU_DSP_NUM_VOICES; i++) if (g_key & (1u << i)) act++;
            g_ctl.rom_misses = g_rom_misses;
            g_ctl.active_voices = act;
            g_ctl.cmd = SPU_DSP_CMD_IDLE;
            g_ctl.done = ++done_seq;
            dma_put_fenced(&g_ctl, ctl_ea, 128u);
        }
    }
    spu_thread_exit(0);
    return 0;
}
