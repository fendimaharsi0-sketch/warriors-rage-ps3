#pragma once
#include <stdint.h>
#include <stddef.h>
#include <cstdio>

// Compact, lock-free 2-way set-associative file-backed ROM block cache for PS3.
// Keeps huge read-only arcade ROMs (scrtile 64 MB, sprtile 64 MB, cartrom 32 MB)
// comfortably inside PS3's 256 MB XDR RAM budget.
class Ps3RomCache {
public:
    Ps3RomCache() = default;
    ~Ps3RomCache();

    bool open(const char* path, uint32_t file_size, uint32_t block_shift, uint32_t num_sets, const char* tag);
    void close();
    bool is_open() const { return m_fp != nullptr; }

    inline uint8_t read_u8(uint32_t offset) {
        if (offset >= m_file_size) return 0;
        const uint8_t* blk = fetch_block(offset >> m_block_shift);
        return blk ? blk[offset & m_block_mask] : 0;
    }

    inline uint32_t read_u32(uint32_t offset) {
        offset &= ~3u;
        if (offset + 4 > m_file_size) return 0xFFFFFFFFu;
        const uint8_t* blk = fetch_block(offset >> m_block_shift);
        if (!blk) return 0xFFFFFFFFu;
        return *(const uint32_t*)(blk + (offset & m_block_mask));
    }

    // Direct pointer to the start of the cached block containing `offset` (valid until next fetch_block).
    inline const uint8_t* block_ptr(uint32_t offset) {
        if (offset >= m_file_size) return nullptr;
        uint32_t b = offset >> m_block_shift;
        if (b == m_last_block && m_last_ptr) { m_hits++; return m_last_ptr; }
        return fetch_block(b);
    }
    uint32_t block_mask() const { return m_block_mask; }

    void prewarm(uint32_t start_offset, uint32_t length);

    uint32_t size() const { return m_file_size; }
    uint64_t hits() const { return m_hits; }
    uint64_t misses() const { return m_misses; }
    uint32_t cache_bytes() const { return m_sets * 2u * m_block_size; }
    void reset_stats() { m_hits = m_misses = 0; }

private:
    struct Slot {
        uint32_t tag = 0xFFFFFFFFu;
        uint32_t stamp = 0;
        uint8_t* data = nullptr;
    };

    const uint8_t* fetch_block(uint32_t block_idx);

    FILE* m_fp = nullptr;
    uint32_t m_file_size = 0;
    uint32_t m_block_shift = 14;
    uint32_t m_block_size = 16384;
    uint32_t m_block_mask = 16383;
    uint32_t m_sets = 0;
    uint32_t m_set_mask = 0;
    uint32_t m_clock = 0;
    uint32_t m_last_block = 0xFFFFFFFFu;
    const uint8_t* m_last_ptr = nullptr;
    uint8_t* m_pool = nullptr;
    Slot* m_slots = nullptr;
    uint64_t m_hits = 0;
    uint64_t m_misses = 0;
    const char* m_tag = "rom";
};
