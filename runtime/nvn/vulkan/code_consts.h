// Kept shader code constants (exec.c code_const_span): the table and the block allocator, without any Vulkan,
// so tools/test_code_consts.c can exercise them alone. A table entry is one set of constants already copied into
// device memory, keyed by a hash of the bytes kept (the `have` bytes at the constants) plus their size; a block
// is one device buffer the copies are packed into. cc_reserve answers CC_HIT (already kept), CC_NEW (space
// reserved in a block: copy the bytes there, creating the block's buffer first when *fresh) or CC_FALLBACK
// (table full or no block space: the caller copies per submission as before). cc_cancel undoes a reservation
// whose block creation failed. cc_reset (vk_exec_reset) empties the table and every block's used count; the
// blocks themselves stay, to be filled again from the first one.
#pragma once
#include <stdbool.h>
#include <stdint.h>
#include <string.h>

#define CC_TAB 8192
#define CC_BLOCK (16ull << 20)
#define CC_MAX_BLOCKS 64

enum { CC_FALLBACK = 0, CC_HIT = 1, CC_NEW = 2 };

typedef struct { uint64_t hash, size, have, off; uint32_t block, used; } CcEntry;
typedef struct { uint64_t used; } CcBlock;
typedef struct {
    CcEntry *tab; int tab_size;        // power of two
    CcBlock *blocks; int nblocks, max_blocks;
    uint64_t block_size;
    int used_count;
} CcState;

static inline void cc_init(CcState *st, CcEntry *tab, int tab_size, CcBlock *blocks, int max_blocks, uint64_t block_size) {
    memset(st, 0, sizeof *st);
    st->tab = tab, st->tab_size = tab_size, st->blocks = blocks, st->max_blocks = max_blocks, st->block_size = block_size;
}

static inline void cc_reset(CcState *st) {  // (vk_exec_reset: blocks stay allocated, empty again)
    memset(st->tab, 0, (size_t)st->tab_size * sizeof *st->tab);
    st->used_count = 0;
    for (int i = 0; i < st->nblocks; i++) st->blocks[i].used = 0;
}

// The key of one set of constants: a hash of the bytes that are kept (have of them) and of the declared size.
static inline uint64_t cc_content_hash(const void *data, uint64_t have, uint64_t size) {
    // Every kept byte, on every use: a constant changed since the copy was made gets another key (the program
    // fingerprint alone, taken once and sampled at four words, kept serving the old bytes). Few bytes, cheap.
    const uint8_t *b = (const uint8_t *)data;
    uint64_t h = 0xcbf29ce484222325ull;
    for (uint64_t i = 0; i < have; i++) { h ^= b[i]; h *= 0x100000001B3ull; }
    h ^= size * 0x9E3779B97F4A7C15ull; h *= 0x100000001B3ull;
    h ^= have * 0xC2B2AE3D27D4EB4Full; h *= 0x100000001B3ull;
    return h ? h : 1;
}

// Reserve the space of one copy of `need` bytes (256-aligned, as the caller computes it) in the first block with
// room; a new block is taken only when none has room. *fresh: the block was just taken (its buffer must be created
// by the caller before anything is copied into it).
static inline int cc_reserve(CcState *st, uint64_t hash, uint64_t have, uint64_t size, uint64_t need, CcEntry **out, bool *fresh) {
    *fresh = false;
    if (!st->tab || st->tab_size <= 0) return CC_FALLBACK;
    uint32_t mask = (uint32_t)st->tab_size - 1, slot = (uint32_t)(hash ^ (hash >> 29)) & mask;
    for (int probe = 0; probe < 16; probe++, slot = (slot + 1) & mask) {
        CcEntry *e = &st->tab[slot];
        if (!e->used) break;
        if (e->hash == hash && e->size == size && e->have == have) { *out = e; return CC_HIT; }
    }
    if (st->used_count >= st->tab_size * 3 / 4) return CC_FALLBACK;  // (full: copied per submission)
    uint32_t s = (uint32_t)(hash ^ (hash >> 29)) & mask;
    int probe;
    for (probe = 0; probe < 16 && st->tab[s].used; probe++) s = (s + 1) & mask;
    if (probe == 16) return CC_FALLBACK;  // (no empty slot within the probe window: an entry past it would never be found)
    int blk = -1;
    uint64_t off = 0;
    for (int i = 0; i < st->nblocks; i++)  // (first block with room: after a reset, refill from the first block)
        if (st->blocks[i].used + need <= st->block_size) { blk = i, off = st->blocks[i].used, st->blocks[i].used += need; break; }
    if (blk < 0 && st->nblocks < st->max_blocks) {
        blk = st->nblocks++;
        st->blocks[blk].used = need, *fresh = true;
    }
    if (blk < 0) return CC_FALLBACK;
    CcEntry *e = &st->tab[s];
    *e = (CcEntry){hash, size, have, off, (uint32_t)blk, 1};
    st->used_count++;
    *out = e;
    return CC_NEW;
}

static inline void cc_cancel(CcState *st, CcEntry *e, uint64_t need) {  // (block creation failed after reserving)
    int blk = (int)e->block;
    uint64_t off = e->off;
    memset(e, 0, sizeof *e);
    st->used_count--;
    if (st->blocks[blk].used == off + need) st->blocks[blk].used = off;
}
