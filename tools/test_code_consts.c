// Tests of runtime/nvn/vulkan/code_consts.h (the kept shader code constants: table + block allocator, no Vulkan).
// put() mirrors exec.c code_const_span: need is the size aligned to 256, the key is cc_content_hash of the kept
// bytes plus the size, and a fresh block only counts as created (no Vulkan buffer behind it here).
#include <stdio.h>
#include <string.h>
#include "../runtime/nvn/vulkan/code_consts.h"

static int fails;
#define CHECK(cond, msg) do { \
    if (cond) printf("ok: %s\n", msg); \
    else { printf("FAIL: %s (%s:%d)\n", msg, __FILE__, __LINE__); fails++; } } while (0)

typedef struct { CcState st; CcEntry tab[64]; CcBlock blk[64]; int created; } Fx;
static void fx_init(Fx *f, int tab_size, int max_blocks, uint64_t block_size) {
    memset(f, 0, sizeof *f);
    cc_init(&f->st, f->tab, tab_size, f->blk, max_blocks, block_size);
}
static int put(Fx *f, const void *data, uint64_t have, uint64_t size, CcEntry **out) {
    bool fresh = false;
    int r = cc_reserve(&f->st, cc_content_hash(data, have, size), have, size, (size + 255) & ~255ull, out, &fresh);
    if (fresh) f->created++;
    return r;
}

int main(void) {
    uint8_t a[64], b[64];
    for (int i = 0; i < 64; i++) a[i] = (uint8_t)(i * 7 + 1);
    memcpy(b, a, sizeof a);
    CcEntry *e1 = NULL, *e2 = NULL;

    // 1. the same constants are reused
    Fx f;
    fx_init(&f, 64, 4, 1 << 20);
    CHECK(put(&f, a, 64, 256, &e1) == CC_NEW, "1a first use copies in");
    CHECK(put(&f, a, 64, 256, &e2) == CC_HIT && e2 == e1, "1b same constants reused");

    // 2. same program and length, one middle constant changed: not reused (the pre-fix key missed this)
    b[32] ^= 0xff;  // (a middle word: not one of the four shader_fp_check samples of a 16-word buffer)
    CHECK(put(&f, b, 64, 256, &e2) == CC_NEW && e2 != e1, "2 changed middle constant not reused");

    // 3. the same constants under another size are not confused
    CHECK(put(&f, a, 64, 512, &e2) == CC_NEW && e2 != e1, "3 same constants, other size not confused");
    CHECK(put(&f, a, 64, 256, &e2) == CC_HIT && e2 == e1, "3b original size still hits its entry");

    // 4a. no blocks at all: fallback (copied per submission), no crash
    Fx f4;
    fx_init(&f4, 64, 0, 1 << 20);
    CHECK(put(&f4, a, 64, 256, &e1) == CC_FALLBACK, "4a no blocks: fallback");
    // 4b. blocks exhausted: fallback
    fx_init(&f4, 64, 1, 256);
    CHECK(put(&f4, a, 64, 256, &e1) == CC_NEW, "4b first constant fills the only block");
    uint8_t other[64];
    memset(other, 0x77, sizeof other);
    CHECK(put(&f4, other, 64, 256, &e2) == CC_FALLBACK, "4b no block space: fallback");
    // 4c. table full (3/4 of 16): fallback
    Fx f4c;
    fx_init(&f4c, 16, 4, 1 << 20);
    int full_ok = 1;
    for (int i = 0; i < 12; i++) {
        uint8_t d[64];
        memset(d, i + 1, sizeof d);
        full_ok &= put(&f4c, d, 64, 256, &e1) == CC_NEW;
    }
    CHECK(full_ok, "4c twelve constants kept");
    uint8_t extra[64];
    memset(extra, 0xee, sizeof extra);
    CHECK(put(&f4c, extra, 64, 256, &e1) == CC_FALLBACK, "4c table full: fallback");
    // 4d. the 16 probe slots from a hash all taken by others: fallback, and no unreachable entry is stored
    Fx f4d;
    fx_init(&f4d, 32, 4, 1 << 20);
    for (int i = 0; i < 16; i++) f4d.tab[i] = (CcEntry){0x1000 + (uint64_t)i, 256, 64, 0, 0, 1};
    f4d.st.used_count = 16;
    uint8_t probe_data[64] = {0};
    int found = 0;
    for (int v = 0; v < 4096 && !found; v++) {
        probe_data[0] = (uint8_t)v, probe_data[1] = (uint8_t)(v >> 8);
        uint64_t h = cc_content_hash(probe_data, 64, 256);
        found = ((h ^ (h >> 29)) & 31) == 0;
    }
    CHECK(found && put(&f4d, probe_data, 64, 256, &e1) == CC_FALLBACK && f4d.st.used_count == 16,
          "4d full probe window: fallback, nothing stored past it");

    // 5. 100 resets: the block count must not grow (blocks are refilled from the first)
    Fx f5;
    fx_init(&f5, 64, 64, 512);  // (two 256-byte copies per block; five constants need three blocks)
    uint8_t sets[5][64];
    for (int i = 0; i < 5; i++) memset(sets[i], 0x10 + i, 64);
    int first_ok = 1;
    for (int i = 0; i < 5; i++) first_ok &= put(&f5, sets[i], 64, 256, &e1) == CC_NEW;
    int nblocks1 = f5.st.nblocks;
    CHECK(first_ok && nblocks1 == 3, "5a five constants take three blocks");
    int stable = 1;
    for (int r = 0; r < 100; r++) {
        cc_reset(&f5.st);
        for (int i = 0; i < 5; i++) stable &= put(&f5, sets[i], 64, 256, &e1) == CC_NEW;
        stable &= f5.st.nblocks == nblocks1;
    }
    CHECK(stable, "5b 100 resets: block count does not grow");
    printf("blocks after first fill %d, after 100 resets %d (created %d)\n", nblocks1, f5.st.nblocks, f5.created);

    printf(fails ? "FAILURES: %d\n" : "ALL PASS\n", fails);
    return fails != 0;
}
