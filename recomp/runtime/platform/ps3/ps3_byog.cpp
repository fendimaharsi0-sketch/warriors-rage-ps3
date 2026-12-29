// On-PS3 BYOG (Bring Your Own Game) asset extractor for SamuRecomp 2.
// Allows distributing a clean, ROM-free public PKG: users place their own MAME ROM zips
// (sams64_2.zip + hng64.zip, or already-extracted ROM files) on /dev_hdd0/ROMS or any
// USB drive (/dev_usb000..007), and the PS3 verifies every chip by exact (size, CRC-32),
// interleaves/reorders them into flat big-endian runtime assets, and boots straight in.

#include "ps3_log.h"
#include "ps3_input.h"
#include "ps3_rsx.h"

#include <algorithm>
#include <cctype>
#include <cstdio>
#include <cstdlib>
#include <cstring>
#include <dirent.h>
#include <string>
#include <sys/stat.h>
#include <vector>

#ifdef __lv2ppu__
#include <io/pad.h>
#include <sysutil/sysutil.h>
#include <unistd.h>
#endif

extern volatile bool g_ps3_quit_requested;
extern "C" {
void ps3_rsx_show_status_screen(const char* title, const char* const* lines, int nlines, int progress_pct, uint32_t accent_color);
void ps3_rsx_release_status_buf(void);
}

namespace {

// ---- Expected MAME sams64_2 + hng64 ROM catalog (matched strictly by size + CRC-32) ----
struct RomSpec {
    const char* name;
    uint32_t size;
    uint32_t crc;
    bool required;
};

constexpr int NUM_GAME_ROMS = 38;
static const RomSpec kGameRoms[NUM_GAME_ROMS] = {
    // Program ROMs (0..7)
    {"005pr01a.81",  0x400000u, 0xA69D7700u, true},
    {"005pr02a.82",  0x400000u, 0x38B9E6B3u, true},
    {"005pr03a.83",  0x400000u, 0x0BC738A8u, true},
    {"005pr04a.84",  0x400000u, 0x6B504852u, true},
    {"005pr05a.85",  0x400000u, 0x32A743D3u, true},
    {"005pr06a.86",  0x400000u, 0xC09FA615u, true},
    {"005pr07a.87",  0x400000u, 0x44286AD3u, true},
    {"005pr08a.88",  0x400000u, 0xD094EB67u, true},
    // Scroll tile ROMs (8..15)
    {"005sc01a.97",  0x800000u, 0x7F11CDA9u, true},
    {"005sc02a.99",  0x800000u, 0x87D1E1A7u, true},
    {"005sc03a.101", 0x800000u, 0xA5D4C535u, true},
    {"005sc04a.103", 0x800000u, 0x14930D77u, true},
    {"005sc05a.98",  0x800000u, 0x4475A3F8u, true},
    {"005sc06a.100", 0x800000u, 0x41C0FBBDu, true},
    {"005sc07a.102", 0x800000u, 0x3505B198u, true},
    {"005sc08a.104", 0x800000u, 0x3139E413u, true},
    // Sound ROMs (16..19)
    {"005sd01a.77",  0x400000u, 0x8F68150Fu, true},
    {"005sd02a.78",  0x400000u, 0x6B4DA6A0u, true},
    {"005sd03a.79",  0x400000u, 0xA529FAB3u, true},
    {"005sd04a.80",  0x400000u, 0xDCA95EADu, true},
    // Sprite ROMs (20..27)
    {"005sp01a.105", 0x800000u, 0x68EEFEE5u, true},
    {"005sp02a.109", 0x800000u, 0x5D9A49B9u, true},
    {"005sp03a.113", 0x800000u, 0x9B6530FEu, true},
    {"005sp04a.117", 0x800000u, 0xD4E422CEu, true},
    {"005sp05a.106", 0x400000u, 0xD8B1FB26u, true},
    {"005sp06a.110", 0x400000u, 0x87ED72A0u, true},
    {"005sp07a.114", 0x400000u, 0x8EB3C173u, true},
    {"005sp08a.118", 0x400000u, 0x05486FBCu, true},
    // Texture ROMs (28..31)
    {"005tx01a.1",   0x400000u, 0x05A4CEB7u, true},
    {"005tx02a.2",   0x400000u, 0xB7094C69u, true},
    {"005tx03a.3",   0x400000u, 0x34764891u, true},
    {"005tx04a.4",   0x400000u, 0x6BE50882u, true},
    // Vertex ROMs (32..37)
    {"005vt01a.17",  0x400000u, 0x48A61479u, true},
    {"005vt02a.18",  0x400000u, 0xBA9100C8u, true},
    {"005vt03a.19",  0x400000u, 0xF54A28DEu, true},
    {"005vt04a.20",  0x400000u, 0x57AD79C7u, true},
    {"005vt05a.21",  0x400000u, 0x49C82BECu, true},
    {"005vt06a.22",  0x400000u, 0x7BA05B6Cu, true},
};

constexpr int NUM_SYS_ROMS = 5;
static const RomSpec kSysRoms[NUM_SYS_ROMS] = {
    {"brom1.bin",       0x80000u, 0xA30DD3DEu, true},
    {"tmp87ph40an.bin", 0x08000u, 0xB70DF21Fu, true},
    {"bios_us.bin",     0x80000u, 0xAB5948D6u, false},
    {"bios_export.bin", 0x80000u, 0xBBF07EC6u, false},
    {"bios_korea.bin",  0x80000u, 0xAC953E2Eu, false},
};

// ---- IEEE 802.3 CRC-32 ----
static uint32_t g_crc_tbl[256];
static bool g_crc_ready = false;

static void init_crc32(void) {
    if (g_crc_ready) return;
    for (uint32_t i = 0; i < 256; i++) {
        uint32_t c = i;
        for (int k = 0; k < 8; k++) c = (c & 1u) ? (0xEDB88320u ^ (c >> 1)) : (c >> 1);
        g_crc_tbl[i] = c;
    }
    g_crc_ready = true;
}

static uint32_t crc32_update(uint32_t crc, const uint8_t* data, size_t len) {
    init_crc32();
    uint32_t c = ~crc;
    for (size_t i = 0; i < len; i++) c = g_crc_tbl[(c ^ data[i]) & 0xFFu] ^ (c >> 8);
    return ~c;
}

// ---- Little-endian helpers (PS3 PowerPC is Big-Endian!) ----
static inline uint16_t rd16le(const uint8_t* p) {
    return (uint16_t)p[0] | ((uint16_t)p[1] << 8);
}
static inline uint32_t rd32le(const uint8_t* p) {
    return (uint32_t)p[0] | ((uint32_t)p[1] << 8) | ((uint32_t)p[2] << 16) | ((uint32_t)p[3] << 24);
}

// ---- Compact RFC 1951 DEFLATE decompressor (streaming, zero external dependencies) ----
struct InflateState {
    FILE* fp = nullptr;
    uint32_t comp_rem = 0;
    uint8_t in_buf[16384];
    size_t in_pos = 0, in_len = 0;
    uint64_t bitbuf = 0;
    int bitcnt = 0;
    uint8_t window[32768];
    uint32_t win_pos = 0;
    uint8_t* out_dst = nullptr;
    size_t out_cap = 0;
    size_t out_pos = 0;
    bool eof_err = false;

    bool fill_in() {
        if (comp_rem == 0) return false;
        size_t want = (comp_rem < sizeof(in_buf)) ? (size_t)comp_rem : sizeof(in_buf);
        size_t got = fread(in_buf, 1, want, fp);
        if (got == 0) { eof_err = true; return false; }
        in_pos = 0; in_len = got;
        comp_rem -= (uint32_t)got;
        return true;
    }

    int next_byte() {
        if (in_pos >= in_len) {
            if (!fill_in()) return -1;
        }
        return in_buf[in_pos++];
    }

    void need_bits(int n) {
        while (bitcnt < n) {
            int b = next_byte();
            if (b < 0) { eof_err = true; return; }
            bitbuf |= ((uint64_t)(uint8_t)b) << bitcnt;
            bitcnt += 8;
        }
    }

    uint32_t read_bits(int n) {
        if (n == 0) return 0;
        need_bits(n);
        uint32_t v = (uint32_t)(bitbuf & ((1ULL << n) - 1ULL));
        bitbuf >>= n;
        bitcnt -= n;
        return v;
    }

    void align_byte() {
        int drop = bitcnt & 7;
        bitbuf >>= drop;
        bitcnt -= drop;
    }

    bool emit_byte(uint8_t b) {
        window[win_pos++ & 32767u] = b;
        if (out_pos >= out_cap) return false;
        out_dst[out_pos++] = b;
        return true;
    }
};

struct HuffTable {
    static constexpr int MAXBITS = 15;
    static constexpr int FASTBITS = 9;
    static constexpr int FASTSIZE = 1 << FASTBITS;
    uint16_t count[MAXBITS + 1];
    uint16_t symbol[288];
    uint32_t fast[FASTSIZE]; // (len << 16) | sym (0 = slow path)
    int max_len = 0;

    bool build(const uint8_t* lengths, int num_syms) {
        memset(count, 0, sizeof(count));
        max_len = 0;
        for (int i = 0; i < num_syms; i++) {
            uint8_t l = lengths[i];
            if (l > MAXBITS) return false;
            count[l]++;
            if (l > max_len) max_len = l;
        }
        if (count[0] == num_syms) {
            memset(fast, 0, sizeof(fast));
            return true;
        }
        // Check over-subscribed
        int left = 1;
        for (int len = 1; len <= MAXBITS; len++) {
            left <<= 1;
            left -= count[len];
            if (left < 0) return false;
        }
        uint16_t offs[MAXBITS + 1];
        offs[1] = 0;
        for (int len = 1; len < MAXBITS; len++) offs[len + 1] = (uint16_t)(offs[len] + count[len]);
        memset(symbol, 0, sizeof(symbol));
        memset(fast, 0, sizeof(fast));
        uint16_t next_code[MAXBITS + 1];
        int code = 0;
        for (int len = 1; len <= MAXBITS; len++) {
            code = (code + count[len - 1]) << 1;
            next_code[len] = (uint16_t)code;
        }
        for (int sym = 0; sym < num_syms; sym++) {
            int len = lengths[sym];
            if (len == 0) continue;
            symbol[offs[len]++] = (uint16_t)sym;
            uint32_t c = next_code[len]++;
            if (len <= FASTBITS) {
                // Reverse bits for LSB-first DEFLATE bitstream
                uint32_t rev = 0;
                for (int b = 0; b < len; b++) rev = (rev << 1) | ((c >> b) & 1u);
                uint32_t step = 1u << len;
                uint32_t val = ((uint32_t)len << 16) | (uint32_t)sym;
                for (uint32_t idx = rev; idx < (uint32_t)FASTSIZE; idx += step) fast[idx] = val;
            }
        }
        return true;
    }

    int decode(InflateState& st) const {
        if (st.bitcnt < MAXBITS) {
            while (st.bitcnt < MAXBITS && !st.eof_err) {
                if (st.in_pos >= st.in_len && !st.fill_in()) break;
                st.bitbuf |= ((uint64_t)st.in_buf[st.in_pos++]) << st.bitcnt;
                st.bitcnt += 8;
            }
        }
        uint32_t entry = fast[st.bitbuf & (FASTSIZE - 1u)];
        if (entry) {
            int len = (int)(entry >> 16);
            if (st.bitcnt < len) { st.eof_err = true; return -1; }
            st.bitbuf >>= len;
            st.bitcnt -= len;
            return (int)(entry & 0xFFFFu);
        }
        // Slow path for codes > FASTBITS
        int code = 0, first = 0, index = 0;
        for (int len = 1; len <= MAXBITS; len++) {
            if (st.bitcnt < 1) {
                int b = st.next_byte();
                if (b < 0) { st.eof_err = true; return -1; }
                st.bitbuf |= ((uint64_t)(uint8_t)b) << st.bitcnt;
                st.bitcnt += 8;
            }
            code |= (int)(st.bitbuf & 1u);
            st.bitbuf >>= 1;
            st.bitcnt--;
            int c = count[len];
            if (code - c < first) return (int)symbol[index + (code - first)];
            index += c;
            first += c;
            first <<= 1;
            code <<= 1;
        }
        return -1;
    }
};

static bool inflate_to_buf(FILE* fp, uint32_t comp_size, uint8_t* dst, size_t expected_size) {
    static const uint16_t kLenBase[29] = {
        3,4,5,6,7,8,9,10,11,13,15,17,19,23,27,31,
        35,43,51,59,67,83,99,115,131,163,195,227,258
    };
    static const uint8_t kLenExt[29] = {
        0,0,0,0,0,0,0,0,1,1,1,1,2,2,2,2,3,3,3,3,4,4,4,4,5,5,5,5,0
    };
    static const uint16_t kDistBase[30] = {
        1,2,3,4,5,7,9,13,17,25,33,49,65,97,129,193,
        257,385,513,769,1025,1537,2049,3073,4097,6145,8193,12289,16385,24577
    };
    static const uint8_t kDistExt[30] = {
        0,0,0,0,1,1,2,2,3,3,4,4,5,5,6,6,7,7,8,8,9,9,10,10,11,11,12,12,13,13
    };
    static const uint8_t kOrder[19] = {
        16,17,18,0,8,7,9,6,10,5,11,4,12,3,13,2,14,1,15
    };

    InflateState* st = new InflateState();
    if (!st) return false;
    st->fp = fp;
    st->comp_rem = comp_size;
    st->out_dst = dst;
    st->out_cap = expected_size;

    HuffTable lit_tbl, dist_tbl, code_tbl;
    bool ok = true;
    int last = 0;

    while (!last && ok) {
        last = (int)st->read_bits(1);
        uint32_t btype = st->read_bits(2);
        if (st->eof_err) { ok = false; break; }

        if (btype == 0) {
            st->align_byte();
            uint32_t len = st->read_bits(16);
            uint32_t nlen = st->read_bits(16);
            if (st->eof_err || (len ^ 0xFFFFu) != nlen) { ok = false; break; }
            for (uint32_t i = 0; i < len; i++) {
                int b = (int)st->read_bits(8);
                if (st->eof_err || !st->emit_byte((uint8_t)b)) { ok = false; break; }
            }
            continue;
        } else if (btype == 1) {
            uint8_t ll[288], dl[32];
            for (int i = 0; i <= 143; i++) ll[i] = 8;
            for (int i = 144; i <= 255; i++) ll[i] = 9;
            for (int i = 256; i <= 279; i++) ll[i] = 7;
            for (int i = 280; i <= 287; i++) ll[i] = 8;
            for (int i = 0; i < 32; i++) dl[i] = 5;
            if (!lit_tbl.build(ll, 288) || !dist_tbl.build(dl, 32)) { ok = false; break; }
        } else if (btype == 2) {
            int nlen = (int)st->read_bits(5) + 257;
            int ndist = (int)st->read_bits(5) + 1;
            int ncode = (int)st->read_bits(4) + 4;
            if (st->eof_err || nlen > 286 || ndist > 30) { ok = false; break; }
            uint8_t cl[19] = {};
            for (int i = 0; i < ncode; i++) cl[kOrder[i]] = (uint8_t)st->read_bits(3);
            if (st->eof_err || !code_tbl.build(cl, 19)) { ok = false; break; }
            uint8_t lens[286 + 30] = {};
            int idx = 0;
            while (idx < nlen + ndist) {
                int sym = code_tbl.decode(*st);
                if (sym < 0) { ok = false; break; }
                if (sym < 16) {
                    lens[idx++] = (uint8_t)sym;
                } else {
                    uint8_t val = 0;
                    int rep = 0;
                    if (sym == 16) {
                        if (idx == 0) { ok = false; break; }
                        val = lens[idx - 1];
                        rep = 3 + (int)st->read_bits(2);
                    } else if (sym == 17) {
                        rep = 3 + (int)st->read_bits(3);
                    } else {
                        rep = 11 + (int)st->read_bits(7);
                    }
                    if (st->eof_err || idx + rep > nlen + ndist) { ok = false; break; }
                    for (int r = 0; r < rep; r++) lens[idx++] = val;
                }
            }
            if (!ok || !lit_tbl.build(lens, nlen) || !dist_tbl.build(lens + nlen, ndist)) { ok = false; break; }
        } else {
            ok = false;
            break;
        }

        // Decode Huffman symbols
        for (;;) {
            int sym = lit_tbl.decode(*st);
            if (sym < 0) { ok = false; break; }
            if (sym < 256) {
                if (!st->emit_byte((uint8_t)sym)) { ok = false; break; }
            } else if (sym == 256) {
                break;
            } else {
                int lidx = sym - 257;
                if (lidx < 0 || lidx >= 29) { ok = false; break; }
                uint32_t length = kLenBase[lidx] + st->read_bits(kLenExt[lidx]);
                int dsym = dist_tbl.decode(*st);
                if (dsym < 0 || dsym >= 30 || st->eof_err) { ok = false; break; }
                uint32_t dist = kDistBase[dsym] + st->read_bits(kDistExt[dsym]);
                if (st->eof_err || dist == 0 || dist > st->out_pos) { ok = false; break; }
                for (uint32_t k = 0; k < length; k++) {
                    uint8_t b = st->window[(st->win_pos - dist) & 32767u];
                    if (!st->emit_byte(b)) { ok = false; break; }
                }
                if (!ok) break;
            }
        }
    }

    const bool done = ok && !st->eof_err && st->out_pos == expected_size;
    delete st;
    return done;
}

// ---- ZIP + Loose-File Source Index ----
struct RomSource {
    bool found = false;
    bool in_zip = false;
    std::string path;        // path to .zip or loose file
    uint16_t method = 0;     // 0=STORE, 8=DEFLATE
    uint32_t comp_size = 0;
    uint32_t uncomp_size = 0;
    uint32_t crc = 0;
    uint32_t local_off = 0;
};

static bool ends_with_ci(const std::string& s, const char* suf) {
    size_t sl = strlen(suf);
    if (s.size() < sl) return false;
    size_t off = s.size() - sl;
    for (size_t i = 0; i < sl; i++) {
        if (std::tolower((unsigned char)s[off + i]) != std::tolower((unsigned char)suf[i])) return false;
    }
    return true;
}

static bool match_rom_spec(uint32_t size, uint32_t crc, const RomSource& src,
                           RomSource game_src[NUM_GAME_ROMS], RomSource sys_src[NUM_SYS_ROMS]) {
    bool matched = false;
    for (int i = 0; i < NUM_GAME_ROMS; i++) {
        if (!game_src[i].found && kGameRoms[i].size == size && kGameRoms[i].crc == crc) {
            game_src[i] = src;
            game_src[i].found = true;
            matched = true;
        }
    }
    for (int i = 0; i < NUM_SYS_ROMS; i++) {
        if (!sys_src[i].found && kSysRoms[i].size == size && kSysRoms[i].crc == crc) {
            sys_src[i] = src;
            sys_src[i].found = true;
            matched = true;
        }
    }
    return matched;
}

static void scan_zip_file(const std::string& zip_path,
                          RomSource game_src[NUM_GAME_ROMS], RomSource sys_src[NUM_SYS_ROMS]) {
    FILE* fp = fopen(zip_path.c_str(), "rb");
    if (!fp) return;
    fseek(fp, 0, SEEK_END);
    long fsz = ftell(fp);
    if (fsz < 22) { fclose(fp); return; }

    const uint32_t tail_len = (fsz > 65558) ? 65558u : (uint32_t)fsz;
    std::vector<uint8_t> tail(tail_len);
    fseek(fp, fsz - (long)tail_len, SEEK_SET);
    if (fread(tail.data(), 1, tail_len, fp) != tail_len) { fclose(fp); return; }

    int eocd = -1;
    for (int i = (int)tail_len - 22; i >= 0; i--) {
        if (tail[i] == 0x50 && tail[i + 1] == 0x4B && tail[i + 2] == 0x05 && tail[i + 3] == 0x06) {
            eocd = i;
            break;
        }
    }
    if (eocd < 0) { fclose(fp); return; }
    const uint16_t entries = rd16le(&tail[eocd + 10]);
    const uint32_t cd_size = rd32le(&tail[eocd + 12]);
    const uint32_t cd_off  = rd32le(&tail[eocd + 16]);
    if (cd_off + cd_size > (uint32_t)fsz || cd_size > 16u * 1024u * 1024u) { fclose(fp); return; }

    std::vector<uint8_t> cd(cd_size);
    fseek(fp, (long)cd_off, SEEK_SET);
    if (fread(cd.data(), 1, cd_size, fp) != cd_size) { fclose(fp); return; }
    fclose(fp);

    uint32_t pos = 0;
    int hits = 0;
    for (uint16_t e = 0; e < entries && pos + 46 <= cd_size; e++) {
        if (rd32le(&cd[pos]) != 0x02014B50u) break;
        const uint16_t method = rd16le(&cd[pos + 10]);
        const uint32_t crc    = rd32le(&cd[pos + 16]);
        const uint32_t csize  = rd32le(&cd[pos + 20]);
        const uint32_t usize  = rd32le(&cd[pos + 24]);
        const uint16_t fnlen  = rd16le(&cd[pos + 28]);
        const uint16_t exlen  = rd16le(&cd[pos + 30]);
        const uint16_t cmlen  = rd16le(&cd[pos + 32]);
        const uint32_t loff   = rd32le(&cd[pos + 42]);
        pos += 46u + fnlen + exlen + cmlen;
        if (method != 0 && method != 8) continue;
        RomSource rs;
        rs.in_zip = true;
        rs.path = zip_path;
        rs.method = method;
        rs.comp_size = csize;
        rs.uncomp_size = usize;
        rs.crc = crc;
        rs.local_off = loff;
        if (match_rom_spec(usize, crc, rs, game_src, sys_src)) hits++;
    }
    if (hits > 0) PS3_LOGI("byog", "indexed %s (%d ROM matches)", zip_path.c_str(), hits);
}

static bool extract_source_to_buf(const RomSource& src, uint8_t* dst, uint32_t expected_size, uint32_t expected_crc) {
    if (!src.found) return false;
    FILE* fp = fopen(src.path.c_str(), "rb");
    if (!fp) return false;
    bool ok = false;
    if (!src.in_zip) {
        size_t got = fread(dst, 1, expected_size, fp);
        ok = (got == expected_size);
    } else {
        uint8_t lh[30];
        fseek(fp, (long)src.local_off, SEEK_SET);
        if (fread(lh, 1, 30, fp) == 30 && rd32le(lh) == 0x04034B50u) {
            const uint16_t fnlen = rd16le(&lh[26]);
            const uint16_t exlen = rd16le(&lh[28]);
            fseek(fp, (long)src.local_off + 30L + fnlen + exlen, SEEK_SET);
            if (src.method == 0) {
                ok = (src.comp_size == expected_size && fread(dst, 1, expected_size, fp) == expected_size);
            } else if (src.method == 8) {
                ok = inflate_to_buf(fp, src.comp_size, dst, expected_size);
            }
        }
    }
    fclose(fp);
    if (!ok) return false;
    uint32_t crc = crc32_update(0, dst, expected_size);
    if (crc != expected_crc) {
        PS3_LOGE("byog", "CRC mismatch for %s (got=%08X want=%08X)", src.path.c_str(), (unsigned)crc, (unsigned)expected_crc);
        return false;
    }
    return true;
}

static void scan_dir(const char* dir_path, RomSource game_src[NUM_GAME_ROMS], RomSource sys_src[NUM_SYS_ROMS]) {
    DIR* d = opendir(dir_path);
    if (!d) return;
    struct dirent* ent;
    while ((ent = readdir(d)) != nullptr) {
        const char* nm = ent->d_name;
        if (!nm || nm[0] == '.') continue;
        std::string full = std::string(dir_path) + "/" + nm;
        if (ends_with_ci(nm, ".zip")) {
            scan_zip_file(full, game_src, sys_src);
        } else {
            // Loose file fallback: check exact filename + size match, defer full CRC until extract
            for (int i = 0; i < NUM_GAME_ROMS; i++) {
                if (!game_src[i].found && std::string(nm) == kGameRoms[i].name) {
                    struct stat st;
                    if (stat(full.c_str(), &st) == 0 && (uint32_t)st.st_size == kGameRoms[i].size) {
                        RomSource rs; rs.found = true; rs.in_zip = false; rs.path = full;
                        rs.uncomp_size = kGameRoms[i].size; rs.crc = kGameRoms[i].crc;
                        game_src[i] = rs;
                    }
                }
            }
            for (int i = 0; i < NUM_SYS_ROMS; i++) {
                if (!sys_src[i].found && std::string(nm) == kSysRoms[i].name) {
                    struct stat st;
                    if (stat(full.c_str(), &st) == 0 && (uint32_t)st.st_size == kSysRoms[i].size) {
                        RomSource rs; rs.found = true; rs.in_zip = false; rs.path = full;
                        rs.uncomp_size = kSysRoms[i].size; rs.crc = kSysRoms[i].crc;
                        sys_src[i] = rs;
                    }
                }
            }
        }
    }
    closedir(d);
}

static uint64_t file_size_bytes(const std::string& p) {
    struct stat st;
    if (stat(p.c_str(), &st) != 0) return 0;
    return (uint64_t)st.st_size;
}

static void mkdir_p(const std::string& path) {
    std::string cur;
    for (size_t i = 0; i < path.size(); i++) {
        cur.push_back(path[i]);
        if (path[i] == '/' && cur.size() > 1) {
            mkdir(cur.c_str(), 0755);
        }
    }
    mkdir(path.c_str(), 0755);
}

static bool write_all(const std::string& path, const uint8_t* data, size_t len) {
    FILE* f = fopen(path.c_str(), "wb");
    if (!f) return false;
    bool ok = (fwrite(data, 1, len, f) == len);
    fclose(f);
    return ok;
}

static void ui_status(const char* title, const char* l0, const char* l1, const char* l2,
                      const char* l3, const char* l4, int pct, uint32_t accent = 0xFFE0B040u) {
    const char* lines[5] = { l0 ? l0 : "", l1 ? l1 : "", l2 ? l2 : "", l3 ? l3 : "", l4 ? l4 : "" };
    ps3_rsx_show_status_screen(title, lines, 5, pct, accent);
}

} // namespace

extern "C" {

bool ps3_byog_assets_ready(const char* rom_dir) {
    const std::string d = rom_dir;
    return file_size_bytes(d + "/sams64_2/cartrom.bin")    == 0x2000000ULL &&
           file_size_bytes(d + "/sams64_2/scrtile.bin")    == 0x4000000ULL &&
           file_size_bytes(d + "/sams64_2/sprtile.bin")    == 0x4000000ULL &&
           file_size_bytes(d + "/sams64_2/texturerom.bin") == 0x1000000ULL &&
           file_size_bytes(d + "/sams64_2/vertsrom.bin")   == 0x1800000ULL &&
           file_size_bytes(d + "/sams64_2/soundrom.bin")   == 0x1000000ULL &&
           file_size_bytes(d + "/hng64/brom1.bin")         == 0x0080000ULL &&
           file_size_bytes(d + "/hng64/tmp87ph40an.bin")   == 0x0008000ULL;
}

// Host/PS3 reusable extractor engine (ui=false for automated CLI verification).
bool ps3_byog_extract_from_sources(const char* out_dir, const char* const* search_dirs, int num_dirs, bool show_ui) {
    RomSource game_src[NUM_GAME_ROMS];
    RomSource sys_src[NUM_SYS_ROMS];

    if (show_ui) {
        ui_status("BYOG - BRING YOUR OWN GAME SETUP",
                  "SCANNING INTERNAL HDD & USB DRIVES...",
                  "LOOKING FOR: SAMS64_2.ZIP & HNG64.ZIP",
                  "PATHS: /DEV_HDD0/ROMS  /DEV_USB000..007",
                  "", "PLEASE WAIT...", 2);
    }

    for (int i = 0; i < num_dirs; i++) {
        scan_dir(search_dirs[i], game_src, sys_src);
    }

    int miss_game = 0, miss_sys = 0;
    const char* first_miss = "";
    for (int i = 0; i < NUM_GAME_ROMS; i++) {
        if (!game_src[i].found) { if (!miss_game) first_miss = kGameRoms[i].name; miss_game++; }
    }
    for (int i = 0; i < NUM_SYS_ROMS; i++) {
        if (kSysRoms[i].required && !sys_src[i].found) { if (!miss_sys && !miss_game) first_miss = kSysRoms[i].name; miss_sys++; }
    }
    if (miss_game > 0 || miss_sys > 0) {
        PS3_LOGE("byog", "missing ROMs: game=%d sys=%d (first=%s)", miss_game, miss_sys, first_miss);
        if (show_ui) {
            char b1[96], b2[96];
            snprintf(b1, sizeof(b1), "MISSING: %d GAME ROM(S), %d BIOS ROM(S)", miss_game, miss_sys);
            snprintf(b2, sizeof(b2), "FIRST MISSING: %s", first_miss);
            ui_status("BYOG - ROM FILES NOT FOUND",
                      b1, b2,
                      "COPY SAMS64_2.ZIP AND HNG64.ZIP TO:",
                      "/DEV_HDD0/ROMS/ OR USB /ROMS/",
                      "PRESS X: RETRY     O / START: EXIT", -1, 0xFFFF5555u);
        }
        return false;
    }

    const std::string out_sams = std::string(out_dir) + "/sams64_2";
    const std::string out_hng  = std::string(out_dir) + "/hng64";
    mkdir_p(out_sams);
    mkdir_p(out_hng);

    // 1. cartrom.bin (32 MB, big-endian 32-bit words from 4 pairs)
    if (show_ui) ui_status("BYOG - EXTRACTING ASSETS (1/7)", "BUILDING CARTROM.BIN (32 MB)...", "VERIFYING 8 PROGRAM CHIPS (CRC-32)", "", "", "DO NOT POWER OFF PS3", 8);
    {
        uint8_t* lo = (uint8_t*)malloc(0x400000);
        uint8_t* hi = (uint8_t*)malloc(0x400000);
        uint8_t* ch = (uint8_t*)malloc(0x800000);
        FILE* f = fopen((out_sams + "/cartrom.bin").c_str(), "wb");
        bool ok = lo && hi && ch && f;
        for (int p = 0; p < 4 && ok; p++) {
            ok = extract_source_to_buf(game_src[p * 2 + 0], lo, 0x400000u, kGameRoms[p * 2 + 0].crc) &&
                 extract_source_to_buf(game_src[p * 2 + 1], hi, 0x400000u, kGameRoms[p * 2 + 1].crc);
            if (!ok) break;
            for (size_t i = 0; i < 0x200000u; i++) {
                ch[i * 4 + 0] = hi[i * 2 + 1];
                ch[i * 4 + 1] = hi[i * 2 + 0];
                ch[i * 4 + 2] = lo[i * 2 + 1];
                ch[i * 4 + 3] = lo[i * 2 + 0];
            }
            ok = (fwrite(ch, 1, 0x800000u, f) == 0x800000u);
        }
        if (f) fclose(f);
        free(lo); free(hi); free(ch);
        if (!ok) { PS3_LOGE("byog", "cartrom.bin failed"); return false; }
        PS3_LOGI("byog", "wrote cartrom.bin (32 MB)");
    }

    // 2. scrtile.bin (64 MB, interleaved + hng64_reorder streamed in 1 MB chunks -> 65 MB peak!)
    if (show_ui) ui_status("BYOG - EXTRACTING ASSETS (2/7)", "BUILDING SCRTILE.BIN (64 MB)...", "VERIFYING 8 SCROLL TILE CHIPS (CRC-32)", "", "", "DO NOT POWER OFF PS3", 25);
    {
        uint8_t* raw = (uint8_t*)malloc(0x4000000u);
        uint8_t* tmp = (uint8_t*)malloc(0x800000u);
        static const uint32_t kScrOff[8] = {
            0x0000000u, 0x0000001u, 0x2000000u, 0x2000001u,
            0x1000000u, 0x1000001u, 0x3000000u, 0x3000001u
        };
        bool ok = raw && tmp;
        for (int c = 0; c < 8 && ok; c++) {
            const int ri = 8 + c;
            ok = extract_source_to_buf(game_src[ri], tmp, 0x800000u, kGameRoms[ri].crc);
            if (!ok) break;
            uint32_t base = kScrOff[c];
            for (size_t i = 0; i < 0x800000u; i++) raw[base + i * 2u] = tmp[i];
        }
        free(tmp);
        if (ok) {
            uint8_t* outbuf = (uint8_t*)malloc(0x100000u); // 1 MB stream buffer
            FILE* f = fopen((out_sams + "/scrtile.bin").c_str(), "wb");
            ok = outbuf && f;
            constexpr size_t HALF = 0x2000000u;
            constexpr size_t TSZ = 32u;
            size_t opos = 0;
            for (size_t i = 0; i < HALF && ok; i += TSZ) {
                memcpy(outbuf + opos, raw + i + HALF, TSZ);
                memcpy(outbuf + opos + TSZ, raw + i, TSZ);
                opos += TSZ * 2u;
                if (opos == 0x100000u) {
                    ok = (fwrite(outbuf, 1, opos, f) == opos);
                    opos = 0;
                }
            }
            if (ok && opos > 0) ok = (fwrite(outbuf, 1, opos, f) == opos);
            if (f) fclose(f);
            free(outbuf);
        }
        free(raw);
        if (!ok) { PS3_LOGE("byog", "scrtile.bin failed"); return false; }
        PS3_LOGI("byog", "wrote scrtile.bin (64 MB)");
    }

    // 3. sprtile.bin (64 MB, interleaved in 2 x 32 MB halves -> 40 MB peak!)
    if (show_ui) ui_status("BYOG - EXTRACTING ASSETS (3/7)", "BUILDING SPRTILE.BIN (64 MB)...", "VERIFYING 8 SPRITE CHIPS (CRC-32)", "", "", "DO NOT POWER OFF PS3", 50);
    {
        uint8_t* half = (uint8_t*)malloc(0x2000000u);
        uint8_t* tmp  = (uint8_t*)malloc(0x800000u);
        FILE* f = fopen((out_sams + "/sprtile.bin").c_str(), "wb");
        bool ok = half && tmp && f;
        for (int h = 0; h < 2 && ok; h++) {
            const uint32_t csz = (h == 0) ? 0x800000u : 0x400000u;
            for (int c = 0; c < 4 && ok; c++) {
                const int ri = 20 + h * 4 + c;
                ok = extract_source_to_buf(game_src[ri], tmp, csz, kGameRoms[ri].crc);
                if (!ok) break;
                for (size_t i = 0; i < csz; i++) half[i * 4u + (uint32_t)c] = tmp[i];
            }
            if (ok) {
                const size_t used = (size_t)csz * 4u;
                if (used < 0x2000000u) memset(half + used, 0, 0x2000000u - used);
                ok = (fwrite(half, 1, 0x2000000u, f) == 0x2000000u);
            }
        }
        if (f) fclose(f);
        free(half); free(tmp);
        if (!ok) { PS3_LOGE("byog", "sprtile.bin failed"); return false; }
        PS3_LOGI("byog", "wrote sprtile.bin (64 MB)");
    }

    // 4. texturerom.bin (16 MB, 4 x 4 MB straight concat)
    if (show_ui) ui_status("BYOG - EXTRACTING ASSETS (4/7)", "BUILDING TEXTUREROM.BIN (16 MB)...", "VERIFYING 4 TEXTURE CHIPS (CRC-32)", "", "", "DO NOT POWER OFF PS3", 68);
    {
        uint8_t* tmp = (uint8_t*)malloc(0x400000u);
        FILE* f = fopen((out_sams + "/texturerom.bin").c_str(), "wb");
        bool ok = tmp && f;
        for (int c = 0; c < 4 && ok; c++) {
            const int ri = 28 + c;
            ok = extract_source_to_buf(game_src[ri], tmp, 0x400000u, kGameRoms[ri].crc) &&
                 (fwrite(tmp, 1, 0x400000u, f) == 0x400000u);
        }
        if (f) fclose(f);
        free(tmp);
        if (!ok) { PS3_LOGE("byog", "texturerom.bin failed"); return false; }
        PS3_LOGI("byog", "wrote texturerom.bin (16 MB)");
    }

    // 5. vertsrom.bin (24 MB, 2 groups x 3 chips BE uint16 -> 16 MB peak!)
    if (show_ui) ui_status("BYOG - EXTRACTING ASSETS (5/7)", "BUILDING VERTSROM.BIN (24 MB)...", "VERIFYING 6 3D GEOMETRY CHIPS (CRC-32)", "", "", "DO NOT POWER OFF PS3", 78);
    {
        uint8_t* grp = (uint8_t*)malloc(0xC00000u);
        uint8_t* tmp = (uint8_t*)malloc(0x400000u);
        FILE* f = fopen((out_sams + "/vertsrom.bin").c_str(), "wb");
        bool ok = grp && tmp && f;
        for (int g = 0; g < 2 && ok; g++) {
            for (int c = 0; c < 3 && ok; c++) {
                const int ri = 32 + g * 3 + c;
                ok = extract_source_to_buf(game_src[ri], tmp, 0x400000u, kGameRoms[ri].crc);
                if (!ok) break;
                for (size_t i = 0; i < 0x200000u; i++) {
                    grp[i * 6u + (uint32_t)c * 2u + 0u] = tmp[i * 2u + 1u];
                    grp[i * 6u + (uint32_t)c * 2u + 1u] = tmp[i * 2u + 0u];
                }
            }
            if (ok) ok = (fwrite(grp, 1, 0xC00000u, f) == 0xC00000u);
        }
        if (f) fclose(f);
        free(grp); free(tmp);
        if (!ok) { PS3_LOGE("byog", "vertsrom.bin failed"); return false; }
        PS3_LOGI("byog", "wrote vertsrom.bin (24 MB)");
    }

    // 6. soundrom.bin (16 MB, 4 x 4 MB straight concat)
    if (show_ui) ui_status("BYOG - EXTRACTING ASSETS (6/7)", "BUILDING SOUNDROM.BIN (16 MB)...", "VERIFYING 4 AUDIO SAMPLE CHIPS (CRC-32)", "", "", "DO NOT POWER OFF PS3", 89);
    {
        uint8_t* tmp = (uint8_t*)malloc(0x400000u);
        FILE* f = fopen((out_sams + "/soundrom.bin").c_str(), "wb");
        bool ok = tmp && f;
        for (int c = 0; c < 4 && ok; c++) {
            const int ri = 16 + c;
            ok = extract_source_to_buf(game_src[ri], tmp, 0x400000u, kGameRoms[ri].crc) &&
                 (fwrite(tmp, 1, 0x400000u, f) == 0x400000u);
        }
        if (f) fclose(f);
        free(tmp);
        if (!ok) { PS3_LOGE("byog", "soundrom.bin failed"); return false; }
        PS3_LOGI("byog", "wrote soundrom.bin (16 MB)");
    }

    // 7. hng64 BIOS & I/O MCU ROMs
    if (show_ui) ui_status("BYOG - EXTRACTING ASSETS (7/7)", "INSTALLING HNG64 BIOS & I/O MCU...", "VERIFYING CRC-32...", "", "", "ALMOST DONE", 96);
    {
        uint8_t* tmp = (uint8_t*)malloc(0x80000u);
        bool ok = (tmp != nullptr);
        for (int i = 0; i < NUM_SYS_ROMS && ok; i++) {
            if (!sys_src[i].found) {
                if (kSysRoms[i].required) ok = false;
                continue;
            }
            if (!extract_source_to_buf(sys_src[i], tmp, kSysRoms[i].size, kSysRoms[i].crc) ||
                !write_all(out_hng + "/" + kSysRoms[i].name, tmp, kSysRoms[i].size)) {
                if (kSysRoms[i].required) ok = false;
                else PS3_LOGW("byog", "optional BIOS %s failed CRC/write, skipping", kSysRoms[i].name);
            } else {
                PS3_LOGI("byog", "wrote hng64/%s (%u KB)", kSysRoms[i].name, (unsigned)(kSysRoms[i].size / 1024u));
            }
        }
        free(tmp);
        if (!ok) { PS3_LOGE("byog", "hng64 BIOS/MCU failed"); return false; }
    }

    // Write completion stamp last
    const char* stamp = "SAMURECOMP2_BYOG_V1\n";
    write_all(std::string(out_dir) + "/byog.ok", (const uint8_t*)stamp, strlen(stamp));
    PS3_LOGI("byog", "ALL ASSETS VERIFIED & INSTALLED -> %s", out_dir);
    if (show_ui) {
        ui_status("BYOG - SETUP COMPLETE!",
                  "ALL 38 GAME ROMS + HNG64 BIOS VERIFIED!",
                  "ASSETS INSTALLED TO /DEV_HDD0/GAME/SAMS642WR/",
                  "", "LAUNCHING GAME...", "", 100, 0xFF66FFAAu);
    }
    return true;
}

bool ps3_byog_run_installer(const char* out_dir) {
#ifdef __lv2ppu__
    static const char* const kDirs[] = {
        "/dev_hdd0/ROMS",
        "/dev_hdd0/roms",
        "/dev_hdd0/ROMS/hng64",
        "/dev_hdd0/roms/hng64",
        "/dev_hdd0/game/SAMS642WR/USRDIR/roms_zip",
        "/dev_hdd0/game/SAMS642WR/USRDIR",
        "/dev_usb000", "/dev_usb000/ROMS", "/dev_usb000/roms", "/dev_usb000/ROMS/hng64", "/dev_usb000/roms/hng64",
        "/dev_usb001", "/dev_usb001/ROMS", "/dev_usb001/roms", "/dev_usb001/ROMS/hng64", "/dev_usb001/roms/hng64",
        "/dev_usb002", "/dev_usb002/ROMS", "/dev_usb002/roms",
        "/dev_usb003", "/dev_usb003/ROMS", "/dev_usb003/roms",
        "/dev_usb004", "/dev_usb004/ROMS", "/dev_usb004/roms",
        "/dev_usb005", "/dev_usb005/ROMS", "/dev_usb005/roms",
        "/dev_usb006", "/dev_usb006/ROMS", "/dev_usb006/roms",
        "/dev_usb007", "/dev_usb007/ROMS", "/dev_usb007/roms",
    };
    const int ndirs = (int)(sizeof(kDirs) / sizeof(kDirs[0]));

    for (;;) {
        sysUtilCheckCallback();
        if (g_ps3_quit_requested) { ps3_rsx_release_status_buf(); return false; }

        if (ps3_byog_extract_from_sources(out_dir, kDirs, ndirs, true)) {
            usleep(600000);
            ps3_rsx_release_status_buf();
            return true;
        }

        // Wait for user to plug USB / copy ROMs and press X (Retry) or O/START (Exit)
        bool prev_x = true, prev_o = true, prev_st = true; // require fresh press
        for (;;) {
            sysUtilCheckCallback();
            if (g_ps3_quit_requested) { ps3_rsx_release_status_buf(); return false; }
            padInfo info;
            if (ioPadGetInfo(&info) == 0 && info.status[0]) {
                padData d;
                if (ioPadGetData(0, &d) == 0 && d.len > 0) {
                    bool x = (d.BTN_CROSS != 0);
                    bool o = (d.BTN_CIRCLE != 0);
                    bool st = (d.BTN_START != 0);
                    if (x && !prev_x) break; // retry!
                    if ((o && !prev_o) || (st && !prev_st)) {
                        g_ps3_quit_requested = true;
                        ps3_rsx_release_status_buf();
                        return false;
                    }
                    prev_x = x; prev_o = o; prev_st = st;
                }
            }
            usleep(16000);
        }
    }
#else
    (void)out_dir;
    return false;
#endif
}

} // extern "C"
