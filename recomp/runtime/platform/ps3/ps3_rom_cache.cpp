#include "ps3_rom_cache.h"
#include "ps3_log.h"

#include <cstdlib>
#include <cstring>

Ps3RomCache::~Ps3RomCache() {
    close();
}

bool Ps3RomCache::open(const char* path, uint32_t file_size, uint32_t block_shift, uint32_t num_sets, const char* tag) {
    close();
    m_tag = tag ? tag : "rom";
    m_fp = fopen(path, "rb");
    if (!m_fp) {
        PS3_LOGE("cache", "%s: failed to open %s", m_tag, path);
        return false;
    }
    fseek(m_fp, 0, SEEK_END);
    long actual = ftell(m_fp);
    fseek(m_fp, 0, SEEK_SET);
    if (actual <= 0 || (uint32_t)actual < file_size) {
        PS3_LOGW("cache", "%s: %s size=%ld expected=%u", m_tag, path, actual, file_size);
        m_file_size = (actual > 0) ? (uint32_t)actual : 0;
    } else {
        m_file_size = file_size;
    }

    m_block_shift = block_shift;
    m_block_size = 1u << block_shift;
    m_block_mask = m_block_size - 1u;
    m_sets = num_sets; // must be power of two
    m_set_mask = num_sets - 1u;

    const size_t total_slots = (size_t)m_sets * 2u;
    const size_t pool_bytes = total_slots * m_block_size;
    m_pool = (uint8_t*)malloc(pool_bytes);
    m_slots = new Slot[total_slots];
    if (!m_pool || !m_slots) {
        PS3_LOGE("cache", "%s: OOM allocating %u KB cache pool", m_tag, (unsigned)(pool_bytes / 1024));
        close();
        return false;
    }
    for (size_t i = 0; i < total_slots; i++) {
        m_slots[i].tag = 0xFFFFFFFFu;
        m_slots[i].stamp = 0;
        m_slots[i].data = m_pool + i * m_block_size;
    }
    PS3_LOGI("cache", "%s: opened %s (file=%.1f MB, cache=%.1f MB, block=%u KB, %u sets x 2)",
             m_tag, path, m_file_size / 1048576.0, pool_bytes / 1048576.0, m_block_size / 1024u, m_sets);
    return true;
}

void Ps3RomCache::close() {
    if (m_fp) { fclose(m_fp); m_fp = nullptr; }
    if (m_pool) { free(m_pool); m_pool = nullptr; }
    delete[] m_slots;
    m_slots = nullptr;
    m_last_block = 0xFFFFFFFFu;
    m_last_ptr = nullptr;
    m_sets = 0;
}

const uint8_t* Ps3RomCache::fetch_block(uint32_t block_idx) {
    if (block_idx == m_last_block && m_last_ptr) {
        m_hits++;
        return m_last_ptr;
    }
    const uint32_t set_base = (block_idx & m_set_mask) << 1;
    Slot& s0 = m_slots[set_base];
    Slot& s1 = m_slots[set_base + 1];

    if (s0.tag == block_idx) {
        s0.stamp = ++m_clock;
        m_last_block = block_idx;
        m_last_ptr = s0.data;
        m_hits++;
        return s0.data;
    }
    if (s1.tag == block_idx) {
        s1.stamp = ++m_clock;
        m_last_block = block_idx;
        m_last_ptr = s1.data;
        m_hits++;
        return s1.data;
    }

    m_misses++;
    Slot& victim = (s0.stamp <= s1.stamp) ? s0 : s1;
    const uint32_t off = block_idx << m_block_shift;
    uint32_t to_read = m_block_size;
    if (off + to_read > m_file_size) to_read = (off < m_file_size) ? (m_file_size - off) : 0;

    if (to_read > 0) {
        fseek(m_fp, (long)off, SEEK_SET);
        size_t got = fread(victim.data, 1, to_read, m_fp);
        if (got < m_block_size) memset(victim.data + got, 0, m_block_size - got);
    } else {
        memset(victim.data, 0, m_block_size);
    }
    victim.tag = block_idx;
    victim.stamp = ++m_clock;
    m_last_block = block_idx;
    m_last_ptr = victim.data;
    return victim.data;
}

void Ps3RomCache::prewarm(uint32_t start_offset, uint32_t length) {
    if (!m_fp || !length) return;
    uint32_t b0 = start_offset >> m_block_shift;
    uint32_t b1 = (start_offset + length - 1) >> m_block_shift;
    for (uint32_t b = b0; b <= b1; b++) fetch_block(b);
}
