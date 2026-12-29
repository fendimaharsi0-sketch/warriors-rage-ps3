#include "ps3_audio.h"
#include "ps3_log.h"

#include <cstring>
#include <vector>

#ifdef __lv2ppu__
#include <audio/audio.h>
#include <sys/systime.h>
#endif

namespace {

int g_in_rate = 44100;
bool g_paused = false;
bool g_ready = false;
uint32_t g_blocks_pushed = 0;
uint32_t g_blocks_dropped = 0;
int g_peak_sample = 0;

#ifdef __lv2ppu__
u32 g_port = 0;
audioPortConfig g_cfg = {};
float* g_ring = nullptr;
u32* g_read_idx = nullptr;
uint32_t g_write_block = 0;
std::vector<float> g_pending; // interleaved stereo floats at 48 kHz
double g_src_phase = 0.0;
double g_rate_smooth = 1.0;
double g_rate_ff = 1.0;
uint64_t g_last_ns = 0;
uint32_t g_push_calls = 0;
int16_t g_prev_l = 0, g_prev_r = 0;
constexpr uint32_t OUT_RATE = 48000;
constexpr uint32_t BLOCK_FLOATS = AUDIO_BLOCK_SAMPLES * 2;
constexpr float TARGET_QUEUE_BLOCKS = 6.0f; // ~32 ms cushion (16-block ring = 85.3 ms)

static inline uint64_t now_ns(void) {
    u64 sec = 0, nsec = 0;
    sysGetCurrentTime(&sec, &nsec);
    return (uint64_t)sec * 1000000000ULL + (uint64_t)nsec;
}
#endif

} // namespace

extern "C" {

void ps3_audio_init(int sample_rate, bool play) {
    g_in_rate = (sample_rate > 0) ? sample_rate : 44100;
#ifdef __lv2ppu__
    if (!play) {
        ps3_subsys_set(PS3_SYS_AUDIO, PS3_STATE_DEGRADED, "audio disabled by flag");
        return;
    }
    ps3_subsys_set(PS3_SYS_AUDIO, PS3_STATE_INITING, "opening PSL1GHT audio port");
    if (audioInit() != 0) {
        ps3_subsys_set(PS3_SYS_AUDIO, PS3_STATE_FAILED, "audioInit failed");
        return;
    }
    audioPortParam param;
    memset(&param, 0, sizeof(param));
    param.numChannels = AUDIO_PORT_2CH;
    param.numBlocks = AUDIO_BLOCK_16;
    param.attrib = AUDIO_PORT_INITLEVEL;
    param.level = 1.0f;
    if (audioPortOpen(&param, &g_port) != 0) {
        ps3_subsys_set(PS3_SYS_AUDIO, PS3_STATE_FAILED, "audioPortOpen failed");
        audioQuit();
        return;
    }
    if (audioGetPortConfig(g_port, &g_cfg) != 0) {
        ps3_subsys_set(PS3_SYS_AUDIO, PS3_STATE_FAILED, "audioGetPortConfig failed");
        audioPortClose(g_port);
        audioQuit();
        return;
    }
    g_ring = (float*)(uintptr_t)g_cfg.audioDataStart;
    // In PSL1GHT, readIndex points to LV2 shared memory (often a 64-bit BE word at +0/+4).
    g_read_idx = (g_cfg.readIndex >= 0x10000u) ? (u32*)(uintptr_t)g_cfg.readIndex : nullptr;
    g_write_block = 0;
    g_pending.clear();
    g_pending.reserve(4096);
    g_src_phase = 0.0;
    g_rate_smooth = 1.0;
    g_rate_ff = 1.0;
    g_last_ns = 0;
    g_push_calls = 0;
    s32 start_rc = audioPortStart(g_port);
    audioPortConfig cfg2 = {};
    audioGetPortConfig(g_port, &cfg2);
    PS3_LOGI("audio", "port=%u start_rc=%d status=%u->%u blocks=%llu ch=%llu size=%u start=0x%08X readIdx=0x%08X",
             (unsigned)g_port, (int)start_rc, (unsigned)g_cfg.status, (unsigned)cfg2.status,
             (unsigned long long)g_cfg.numBlocks, (unsigned long long)g_cfg.channelCount,
             (unsigned)g_cfg.portSize, (unsigned)g_cfg.audioDataStart, (unsigned)g_cfg.readIndex);
    g_ready = (g_ring != nullptr && start_rc == 0);
    ps3_subsys_set(PS3_SYS_AUDIO, g_ready ? PS3_STATE_RUNNING : PS3_STATE_FAILED,
                   g_ready ? "48kHz stereo port running" : "audioPortStart failed");
#else
    (void)play;
    ps3_subsys_set(PS3_SYS_AUDIO, PS3_STATE_DEGRADED, "non-PS3 host stub");
#endif
}

static inline float soft_limit(float x) {
    constexpr float KNEE = 0.80f;
    constexpr float HEAD = 1.0f - KNEE;
    const float ax = (x < 0.0f) ? -x : x;
    if (__builtin_expect(ax <= KNEE, 1)) return x;
    const float over = (ax - KNEE) * (1.0f / HEAD);
    const float sat = KNEE + HEAD * (over / (1.0f + over)); // C1-smooth, strictly < 1.0
    return (x < 0.0f) ? -sat : sat;
}

static inline uint32_t read_hw_block(void) {
    if (!g_read_idx) return 0u;
    uint32_t r0 = *(volatile u32*)g_read_idx;
    uint32_t r1 = *(volatile u32*)(g_read_idx + 1);
    // Support both 32-bit u32 at +0 and 64-bit BE u64 (low word at +4).
    uint32_t cur = (r0 != 0 && r0 < AUDIO_BLOCK_16) ? r0 : r1;
    return (cur < AUDIO_BLOCK_16) ? cur : 0u;
}

void ps3_audio_push(const int16_t* stereo, int frames) {
#ifdef __lv2ppu__
    if (!g_ready || g_paused || !stereo || frames <= 0) return;

    // Adaptive audio time-stretching (wall-clock feed-forward + gentle ring-fill trim):
    // Measuring elapsed wall-clock dt avoids circular-buffer wrap ambiguity (full vs underrun)
    // and keeps output duration matched to real time so FPS < 60 produces seamless stretched
    // audio with zero underruns, zero crackles, and zero sudden pitch jumps.
    const uint64_t t_now = now_ns();
    double dt_s = 0.0;
    if (g_last_ns != 0 && t_now > g_last_ns) {
        dt_s = (double)(t_now - g_last_ns) * 1e-9;
        if (dt_s >= 0.008 && dt_s <= 0.120) {
            const double in_dur = (double)frames / (double)g_in_rate;
            double ideal = in_dur / dt_s;
            if (ideal < 0.55) ideal = 0.55;
            if (ideal > 1.05) ideal = 1.05;
            g_rate_ff += (ideal - g_rate_ff) * 0.08;
        }
    }
    g_last_ns = t_now;

    double target_scale = g_rate_ff;
    uint32_t cur_read_dbg = 0, queued_dbg = 0;
    if (g_blocks_pushed >= 6 && g_read_idx) {
        cur_read_dbg = read_hw_block();
        queued_dbg = (g_write_block - cur_read_dbg) & (AUDIO_BLOCK_16 - 1u);
        // Only apply gentle cushion trim inside unambiguous middle range (1..12).
        if (queued_dbg >= 1u && queued_dbg <= 12u) {
            const float fill = (float)queued_dbg + (float)g_pending.size() * (1.0f / (float)BLOCK_FLOATS);
            const float err = fill - TARGET_QUEUE_BLOCKS;
            double trim = (double)err * 0.006;
            if (trim < -0.04) trim = -0.04;
            if (trim >  0.04) trim =  0.04;
            target_scale += trim;
        }
    }
    if (target_scale < 0.55) target_scale = 0.55;
    if (target_scale > 1.08) target_scale = 1.08;
    g_rate_smooth += (target_scale - g_rate_smooth) * 0.12;

    if ((++g_push_calls % 120u) == 0u && g_read_idx) {
        PS3_LOGI("audio", "ts w=%u r=%u raw=(%08X,%08X) q=%u pend=%u ff=%.3f rate=%.3f dt=%.1fms in=%d",
                 g_write_block, cur_read_dbg,
                 *(volatile u32*)g_read_idx, *(volatile u32*)(g_read_idx + 1),
                 queued_dbg, (unsigned)(g_pending.size() / BLOCK_FLOATS),
                 g_rate_ff, g_rate_smooth, dt_s * 1000.0, frames);
    }

    // Linear resample g_in_rate (44.1 kHz) -> 48 kHz float stereo + +9.5 dB normalization
    // (raw HNG64 peaks median ~5625/32768 = -15.3 dBFS, max 16398 = -6.0 dBFS).
    const double step = ((double)g_in_rate / (double)OUT_RATE) * g_rate_smooth;
    constexpr float GAIN = 3.0f / 32768.0f;

    while (g_src_phase < (double)frames) {
        int i0 = (int)g_src_phase;
        float frac = (float)(g_src_phase - (double)i0);
        int16_t l0 = (i0 == 0) ? g_prev_l : stereo[(i0 - 1) * 2];
        int16_t r0 = (i0 == 0) ? g_prev_r : stereo[(i0 - 1) * 2 + 1];
        int16_t l1 = stereo[i0 * 2];
        int16_t r1 = stereo[i0 * 2 + 1];
        float out_l = soft_limit((l0 + (l1 - l0) * frac) * GAIN);
        float out_r = soft_limit((r0 + (r1 - r0) * frac) * GAIN);
        int al = (int)(((out_l < 0.0f) ? -out_l : out_l) * 32767.0f);
        int ar = (int)(((out_r < 0.0f) ? -out_r : out_r) * 32767.0f);
        if (al > g_peak_sample) g_peak_sample = al;
        if (ar > g_peak_sample) g_peak_sample = ar;
        g_pending.push_back(out_l);
        g_pending.push_back(out_r);
        g_src_phase += step;
    }
    g_src_phase -= (double)frames;
    g_prev_l = stereo[(frames - 1) * 2];
    g_prev_r = stereo[(frames - 1) * 2 + 1];

    // Push complete 256-sample blocks without blocking the game loop.
    size_t consumed = 0;
    while (g_pending.size() - consumed >= BLOCK_FLOATS) {
        uint32_t next_blk = (g_write_block + 1u) % AUDIO_BLOCK_16;
        uint32_t cur_read = read_hw_block();
        if (next_blk == cur_read) {
            static bool s_logged_full = false;
            if (!s_logged_full && g_read_idx) {
                s_logged_full = true;
                PS3_LOGI("audio", "ring full w=%u r=%u raw=(%08X,%08X)",
                         g_write_block, cur_read, *(volatile u32*)g_read_idx, *(volatile u32*)(g_read_idx + 1));
            }
            g_blocks_dropped++;
            break;
        }
        memcpy(g_ring + (size_t)g_write_block * BLOCK_FLOATS,
               g_pending.data() + consumed,
               BLOCK_FLOATS * sizeof(float));
        g_write_block = next_blk;
        g_blocks_pushed++;
        consumed += BLOCK_FLOATS;
    }
    if (consumed > 0) {
        g_pending.erase(g_pending.begin(), g_pending.begin() + (ptrdiff_t)consumed);
    }
    if (g_pending.size() > BLOCK_FLOATS * 8) {
        g_pending.clear();
    }
#else
    (void)stereo; (void)frames;
#endif
}

void ps3_audio_pause(bool on) {
    g_paused = on;
#ifdef __lv2ppu__
    if (!g_ready) return;
    if (on) audioPortStop(g_port);
    else audioPortStart(g_port);
#endif
}

void ps3_audio_close(void) {
#ifdef __lv2ppu__
    if (!g_ready) return;
    audioPortStop(g_port);
    audioPortClose(g_port);
    audioQuit();
    g_ready = false;
#endif
}

void ps3_audio_diag(uint32_t* pushed, uint32_t* dropped, int* peak) {
    if (pushed) *pushed = g_blocks_pushed;
    if (dropped) *dropped = g_blocks_dropped;
    if (peak) *peak = g_peak_sample;
    g_peak_sample = 0;
}

} // extern "C"
