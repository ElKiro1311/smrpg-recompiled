// Where the guest heap's GPU memory comes from on Linux (issue #37): one block of driver memory (exec.c
// guest_heap_dmabuf) or not (on RADV: lazy chunks). Chosen once, at device creation (device.c heap_block_choose), and
// followed by both files. Plain C with no Vulkan headers: tools/test_heap_choice.py builds it.
#pragma once
#include <stdbool.h>
#include <stdint.h>
#include <stdlib.h>

// The block is system memory (GTT), and the upload ring goes there too where the device-local window is small or full
// (exec.c new_chunk). The ring grows in 64 MB chunks to the most that was ever waiting for the GPU at once: it has no
// limit and never shrinks (vk_transient), so the margin comes from what was seen. The largest in a log: 22 chunks,
// 1408 MB, when a submission failed on an RX 550 with a 3901 MB heap (issue #37; 3328 + 1408 MB). 2048 MB holds that
// ring and 640 MB more for what the driver keeps there itself and the readbacks. With the 3328 MB heap the block is
// used from 5376 MB up: a graphics card with 16 GB of RAM (GTT: about half of it) keeps it.
#define HEAP_DMABUF_MARGIN (2048ull << 20)

typedef struct {
    uint64_t heap_size;  // the size of the type's heap
    bool cached;         // HOST_VISIBLE | HOST_COHERENT | HOST_CACHED (the game's CPU work runs in the block)
} HeapMemType;

typedef struct {
    const char *env_dmabuf;  // LARECOMP_VK_HEAP_DMABUF (NULL: unset): =1 the block, =0 no block
    const char *env_lazy;    // LARECOMP_VK_GMEM_LAZY (NULL: unset): =1 chunks, =0 never chunks
    bool no_gmem;            // LARECOMP_VK_NO_GMEM
    bool radv;
    bool can_map;            // driver memory can be mapped at HEAP_BASE (placed map or dma-buf)
    bool can_chunk;          // lazy chunks work here (exec.c gmem_lazy, gmem_chunk_decide)
} HeapDmabufAsk;

typedef struct {
    bool block;          // the guest heap is one block of driver memory
    int type;            // its memory type (-1: none)
    uint64_t heap_size;  // the system memory heap looked at (0: none)
    uint64_t need;       // guest heap + HEAP_DMABUF_MARGIN
    const char *why;     // for the log
} HeapDmabufChoice;

static inline HeapDmabufChoice heap_dmabuf_choose(const HeapMemType *types, uint32_t count, uint64_t guest_size,
                                                  const HeapDmabufAsk *ask) {
    HeapDmabufChoice c = {.block = false, .type = -1, .heap_size = 0, .need = guest_size + HEAP_DMABUF_MARGIN, .why = ""};
    for (uint32_t i = 0; i < count && c.heap_size < c.need; i++)  // the first cached type that holds it, else the largest
        if (types[i].cached && types[i].heap_size > c.heap_size) c.type = (int)i, c.heap_size = types[i].heap_size;
    bool forced = ask->env_dmabuf && atoi(ask->env_dmabuf);
    bool want_chunks = ask->env_lazy && atoi(ask->env_lazy);
    bool can_chunk = ask->can_chunk && !(ask->env_lazy && !atoi(ask->env_lazy));

    if (ask->no_gmem) c.why = "LARECOMP_VK_NO_GMEM";
    else if (ask->env_dmabuf && !forced) c.why = "LARECOMP_VK_HEAP_DMABUF=0";
    else if (!ask->env_dmabuf && !ask->radv) c.why = "by default only with RADV";
    else if (!ask->can_map) c.why = "no placed map or dma-buf here";
    else if (c.type < 0) c.why = "no cached system memory type";
    else if (forced) c.block = true, c.why = "LARECOMP_VK_HEAP_DMABUF=1";
    else if (want_chunks && can_chunk) c.why = "LARECOMP_VK_GMEM_LAZY=1";
    else if (c.heap_size >= c.need) c.block = true, c.why = "the system memory heap holds it and the margin";
    // (a device without chunks stays as before: the block is tried, and a refused allocation falls back)
    else if (!can_chunk) c.block = true, c.why = "the system memory heap is too small, but chunks can't be used here";
    else c.why = "the system memory heap can't hold it and the margin: chunks";
    return c;
}
