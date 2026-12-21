// (SMRPG) Texture packs: dumping the game's textures to PNG and replacing them with others, usually larger (HD
// textures), from a folder. Settings: Menu > Video > Image > "HD textures" and "Dump textures".
//
// - Texture hash: texpack_key, 64 bits, over the level 0 data as the game provides it (ASTC blocks, or the RGBA8
//   texels) with its width, height and NVN format. It doesn't depend on where the texture is in memory or how it gets
//   there (from the CPU or with a GPU copy). Written in hexadecimal (16 digits) it gives the file name.
// - Dump: <data>/textures-dump/<hash>_<width>x<height>_<format>.png, once per texture (RGBA, the color as the game
//   stores it: sRGB for color textures).
// - Replacement: any PNG in <data>/textures or its subfolders whose name starts with the hash (what follows doesn't
//   matter: "<hash>.png", "<hash>_1024x1024_astc6x6srgb_x4.png", ...). It must have the original's proportions and at
//   least its size; mipmaps are generated. The game still sees the original size (size queries and texel fetches go
//   through the texture's scale, like those of textures at another resolution).
// Replacing and dumping are done by vulkan/textures.c (upload_texture) and exec.c (copy_buffer_to_texture).
#include <SDL3/SDL.h>
#include <ctype.h>
#include <stdio.h>
#include <stdlib.h>
#include <string.h>

#include "vk.h"
#include "../../paths.h"
#include "../../rt.h"

int settings_tex_pack(void), settings_tex_dump(void);  // runtime/settings.c
void vk_save_png(const char *path, const uint8_t *rgba, uint32_t w, uint32_t h);  // device.c
// For the tests (tools/test_texdump.c): whether the dump thread is running, and whether the queue is idle.
bool texdump_thread_alive(void);
bool texdump_queue_idle(void);

// The dump runs on its own low-priority thread: compressing a texture took the render thread up to seconds per
// texture (8.4 s stalls reported). texpack_dump_rgba() only copies the pixels into a queue (bounded, see below)
// and returns; the thread compresses and saves them. LARECOMP_TEXDUMP_QUEUE_MB / LARECOMP_TEXDUMP_DRAIN_MS
// (compile-time switches: the queue cap in MiB and the wait at exit in ms) exist only so the test can use a small
// queue and a short wait; the game has no setting for them.
#ifndef LARECOMP_TEXDUMP_QUEUE_MB
#define LARECOMP_TEXDUMP_QUEUE_MB 512
#endif
#ifndef LARECOMP_TEXDUMP_QUEUE_JOBS
#define LARECOMP_TEXDUMP_QUEUE_JOBS 4096
#endif
#ifndef LARECOMP_TEXDUMP_DRAIN_MS
#define LARECOMP_TEXDUMP_DRAIN_MS 3000
#endif
#define TEXDUMP_QUEUE_BYTES ((uint64_t)LARECOMP_TEXDUMP_QUEUE_MB * 1024 * 1024)

static uint64_t fmix64(uint64_t h) {
    h ^= h >> 33;
    h *= 0xff51afd7ed558ccdull;
    h ^= h >> 33;
    h *= 0xc4ceb9fe1a85ec53ull;
    h ^= h >> 33;
    return h;
}

uint64_t texpack_key(const uint8_t *data, uint32_t row_bytes, uint32_t nrows, uint64_t pitch, uint32_t w, uint32_t h,
                     uint32_t fmt) {
    uint64_t k = 0x534d525054583031ull ^ ((uint64_t)w << 40) ^ ((uint64_t)h << 16) ^ fmt;  // («SMRPTX01»)
    for (uint32_t y = 0; y < nrows; y++) {
        const uint8_t *r = data + (uint64_t)y * pitch;
        uint32_t i = 0;
        for (; i + 8 <= row_bytes; i += 8) {
            uint64_t v;
            memcpy(&v, r + i, 8);
            k = (k ^ v) * 0x9e3779b97f4a7c15ull;
            k ^= k >> 29;
        }
        if (i < row_bytes) {
            uint64_t v = 0;
            memcpy(&v, r + i, row_bytes - i);
            k = (k ^ v) * 0x9e3779b97f4a7c15ull;
            k ^= k >> 29;
        }
    }
    return fmix64(k);
}

// ---------------------------------------------------------------- the index of <data>/textures
typedef struct { uint64_t key; char *path; } Entry;
static Entry *g_tab;
static uint32_t g_cap, g_n;
static bool g_scanned;
static SDL_Mutex *g_lock;

static void tab_put(uint64_t key, const char *path) {
    if ((g_n + 1) * 2 > g_cap) {
        uint32_t nc = g_cap ? g_cap * 2 : 1024;
        Entry *nt = calloc(nc, sizeof *nt);
        for (uint32_t i = 0; i < g_cap; i++)
            if (g_tab[i].path)
                for (uint32_t j = (uint32_t)fmix64(g_tab[i].key) & (nc - 1);; j = (j + 1) & (nc - 1))
                    if (!nt[j].path) { nt[j] = g_tab[i]; break; }
        free(g_tab);
        g_tab = nt;
        g_cap = nc;
    }
    for (uint32_t j = (uint32_t)fmix64(key) & (g_cap - 1);; j = (j + 1) & (g_cap - 1)) {
        if (!g_tab[j].path) { g_tab[j].key = key; g_tab[j].path = SDL_strdup(path); g_n++; return; }
        if (g_tab[j].key == key) return;  // (two files with the same hash: the first one wins)
    }
}

static bool hex16(const char *s, uint64_t *out) {
    uint64_t v = 0;
    for (int i = 0; i < 16; i++) {
        int c = tolower((unsigned char)s[i]), d = c >= '0' && c <= '9' ? c - '0' : c >= 'a' && c <= 'f' ? c - 'a' + 10 : -1;
        if (d < 0) return false;
        v = v << 4 | (uint64_t)d;
    }
    if (isxdigit((unsigned char)s[16])) return false;  // (more than 16 digits: not a hash)
    *out = v;
    return true;
}

static SDL_EnumerationResult scan_cb(void *ud, const char *dir, const char *name) {
    int *depth = ud;
    char full[1024];
    snprintf(full, sizeof full, "%s%s", dir, name);
    SDL_PathInfo pi;
    if (!SDL_GetPathInfo(full, &pi)) return SDL_ENUM_CONTINUE;
    if (pi.type == SDL_PATHTYPE_DIRECTORY) {
        if (*depth < 8) {
            (*depth)++;
            char sub[1040];
            snprintf(sub, sizeof sub, "%s/", full);
            SDL_EnumerateDirectory(sub, scan_cb, ud);
            (*depth)--;
        }
        return SDL_ENUM_CONTINUE;
    }
    size_t n = strlen(name);
    uint64_t key;
    if (n >= 20 && !SDL_strcasecmp(name + n - 4, ".png") && hex16(name, &key)) tab_put(key, full);
    return SDL_ENUM_CONTINUE;
}

// A folder of the data folder; the Spanish name earlier versions gave it, if only that one is there.
static void data_dir(char *out, size_t cap, const char *name, const char *old) {
    const char *root = rt_data_root();
    if (!root || !*root) root = ".";
    SDL_PathInfo pi;
    char o[1024];
    snprintf(out, cap, "%s/%s", root, name);
    snprintf(o, sizeof o, "%s/%s", root, old);
    if (!SDL_GetPathInfo(out, &pi) && SDL_GetPathInfo(o, &pi) && pi.type == SDL_PATHTYPE_DIRECTORY) snprintf(out, cap, "%s", o);
}

static void scan(void) {
    if (g_scanned) return;
    g_scanned = true;
    const char *root = rt_data_root();
    if (!root || !*root) return;
    char dir[1024];
    data_dir(dir, sizeof dir - 1, "textures", "texturas");
    strcat(dir, "/");
    SDL_PathInfo pi;
    if (!SDL_GetPathInfo(dir, &pi) || pi.type != SDL_PATHTYPE_DIRECTORY) {
        LOG("[textures] no HD texture folder (%s)\n", dir);
        return;
    }
    int depth = 0;
    uint64_t t0 = SDL_GetTicks();
    SDL_EnumerateDirectory(dir, scan_cb, &depth);
    LOG("[textures] %u HD textures in %s (%llu ms)\n", g_n, dir, (unsigned long long)(SDL_GetTicks() - t0));
}

// The path of the PNG that replaces the texture with that hash, or NULL.
const char *texpack_lookup(uint64_t key) {
    if (!settings_tex_pack()) return NULL;
    if (!g_lock) g_lock = SDL_CreateMutex();
    SDL_LockMutex(g_lock);
    scan();
    const char *r = NULL;
    if (g_n)
        for (uint32_t j = (uint32_t)fmix64(key) & (g_cap - 1); g_tab[j].path; j = (j + 1) & (g_cap - 1))
            if (g_tab[j].key == key) { r = g_tab[j].path; break; }
    SDL_UnlockMutex(g_lock);
    return r;
}

// Do textures need hashing as they are loaded? With dumping on, or with HD textures in the folder.
bool texpack_active(void) {
    if (settings_tex_dump()) return true;
    if (!settings_tex_pack()) return false;
    if (!g_lock) g_lock = SDL_CreateMutex();
    SDL_LockMutex(g_lock);
    scan();
    bool any = g_n > 0;
    SDL_UnlockMutex(g_lock);
    return any;
}

// The PNG as RGBA8 (tightly packed rows), or NULL.
uint8_t *texpack_load(const char *path, uint32_t *w, uint32_t *h) {
    SDL_Surface *s = SDL_LoadPNG(path);
    if (!s) { LOG("[textures] cannot read %s: %s\n", path, SDL_GetError()); return NULL; }
    SDL_Surface *c = SDL_ConvertSurface(s, SDL_PIXELFORMAT_ABGR8888);  // (in memory: R, G, B, A)
    SDL_DestroySurface(s);
    if (!c) return NULL;
    uint8_t *px = malloc((size_t)c->w * c->h * 4);
    if (px)
        for (int y = 0; y < c->h; y++) memcpy(px + (size_t)y * c->w * 4, (uint8_t *)c->pixels + (size_t)y * c->pitch, (size_t)c->w * 4);
    *w = (uint32_t)c->w;
    *h = (uint32_t)c->h;
    SDL_DestroySurface(c);
    return px;
}

// ---------------------------------------------------------------- dumping
// One background thread compresses and saves; the game only enqueues (bounded below). A texture is marked
// when it is enqueued (or when the game's own copy is handed over, see texpack_dump_rgba_own), and the mark
// is removed if it does not fit in the queue (so it is saved the next time it loads) or if its save fails.
// The marks live in one table of 65536 slots under the same lock as the queue: 0 = empty, UINT64_MAX =
// deleted (searches skip it, inserts reuse it), anything else is a key (key 0 is stored as 1).
// Saving is in two steps: the thread first compresses the PNG in memory, where nothing exists on disk yet;
// then, with a second lock (g_wlock) held that the game thread never takes, it checks that we are not
// quitting and writes the compressed bytes to a ".tmp." name and renames it over the final name. g_dlock
// guards only the queue, the marks and the flags: it is never held across compressing, allocating or disk
// I/O, so a slow disk cannot stall an enqueue. Holding g_wlock across check + write + rename means the
// quit path can never cut a save in half: either the rename happened before g_quitting was set, or nothing
// was written at all. g_quitting is atomic, read by both the game and dump threads without either lock.
// texpack_dump_quit() (registered with atexit when the thread starts, so every exit() path runs it): waits
// until the queue is idle or LARECOMP_TEXDUMP_DRAIN_MS passes, then sets g_quitting and takes and releases
// g_wlock, so a write in flight finishes whole and none starts after. If the queue went idle it joins the
// thread (which then only has to wake up and leave); if the wait ran out it does not wait beyond that: a
// save in flight finishes compressing in memory, sees g_quitting, and writes nothing.
static const char *fmt_name(uint32_t f);  // (below)
#define TEXDUMP_MARK_SLOTS 65536u
#define TEXDUMP_MARK_GONE UINT64_MAX
static uint64_t *g_dumped;   // (the mark table; NULL if its allocation failed: then nothing is marked)
static uint32_t g_mark_n;    // (marks in the table right now)
static bool g_marks_ok;      // (g_dumped is there)

typedef struct DumpJob {
    uint64_t key;
    uint32_t w, h, fmt;
    uint8_t *px;  // owned by the job (the game's copy when handed over, or a fresh copy of its pixels)
} DumpJob;
static DumpJob *g_q;
static uint32_t g_qcap, g_qhead, g_qn;  // fixed ring buffer (g_qcap a power of two, at most QUEUE_JOBS rounded up)
static uint64_t g_qbytes;               // pixels queued right now (waiting, not the one being saved)
static SDL_Mutex *g_dlock;              // queue + marks lock (never held across disk, compression or allocation)
static SDL_Mutex *g_wlock;              // write lock: held only by the dump thread across check + write + rename
                                        // (the game thread never takes it; never held together with g_dlock)
static SDL_Condition *g_work;           // signalled with jobs, and to stop
static SDL_Thread *g_thread;
static SDL_AtomicInt g_thread_running;
static SDL_AtomicInt g_quitting;        // read by both threads without either lock (no lock order to get wrong)
static bool g_overflow_logged, g_saving;  // (g_saving: under g_dlock, a save is in flight right now)
static bool dump_quitting(void) { return SDL_GetAtomicInt(&g_quitting) != 0; }
#ifdef LARECOMP_TEXDUMP_TEST_HOOK
static bool g_hold, g_parked;  // (test only: park the thread before it saves, so a queue can be filled behind its back)
static SDL_AtomicInt g_hold_write, g_parked_write;  // (test only: park inside the write, holding g_wlock)
#endif
static char g_tmpdir[1024];  // the dump folder, remembered for the quit sweep

static SDL_SpinLock g_init_lock;  // (guards the one-time creation below: dump calls can come from two threads at
static bool g_init_done;          //  once, and neither may see the locks half published)
static bool dump_lock_ensure(void) {  // (called with nothing held; the first caller creates them all)
    SDL_LockSpinlock(&g_init_lock);
    if (g_init_done) { SDL_UnlockSpinlock(&g_init_lock); return true; }
    SDL_Mutex *d = SDL_CreateMutex();
    SDL_Mutex *wl = SDL_CreateMutex();
    SDL_Condition *w = SDL_CreateCondition();
    uint32_t cap = 1;
    while (cap < LARECOMP_TEXDUMP_QUEUE_JOBS) cap <<= 1;
    DumpJob *q = calloc(cap, sizeof *q);
    uint64_t *marks = calloc(TEXDUMP_MARK_SLOTS, sizeof(uint64_t));  // (zeroed: every slot empty)
    bool ok = d && wl && w && q;
    if (!ok) {
        if (d) SDL_DestroyMutex(d);
        if (wl) SDL_DestroyMutex(wl);
        if (w) SDL_DestroyCondition(w);
        free(q);
        free(marks);
        SDL_UnlockSpinlock(&g_init_lock);
        return false;
    }
    // (publish everything at once: with the mark table at its final size from the start, marking a texture
    //  never grows or rehashes anything, so an enqueue holds the lock only for one short probe)
    g_dumped = marks;
    g_marks_ok = marks != NULL;
    g_q = q;
    g_qcap = cap;
    g_work = w;
    g_dlock = d;
    g_wlock = wl;
    g_init_done = true;
    SDL_UnlockSpinlock(&g_init_lock);
    return true;
}

// The dump folder (created here, and only here: with dumping off nothing is created).
static const char *dump_dir(void) {
    static char dir[1024];
    if (!g_tmpdir[0]) {
        data_dir(dir, sizeof dir, "textures-dump", "texturas-volcadas");
        SDL_CreateDirectory(dir);
        snprintf(g_tmpdir, sizeof g_tmpdir, "%s", dir);
    }
    return g_tmpdir;
}

// The marks (g_dlock held). mark_probe returns true if k is marked; otherwise *slot is where to insert it
// (UINT32_MAX: no room, the texture is still saved and tried again next load). mark_remove leaves a
// TEXDUMP_MARK_GONE in k's own slot, so another key that happens to share the walk is never unmarked.
static uint32_t mark_home(uint64_t k) { return (uint32_t)fmix64(k) & (TEXDUMP_MARK_SLOTS - 1); }

static bool mark_probe(uint64_t k, uint32_t *slot) {
    *slot = UINT32_MAX;
    if (!g_marks_ok) return false;
    uint32_t first_gone = UINT32_MAX, j = mark_home(k);
    for (uint32_t n = 0; n < TEXDUMP_MARK_SLOTS; n++, j = (j + 1) & (TEXDUMP_MARK_SLOTS - 1)) {
        uint64_t v = g_dumped[j];
        if (v == k) return true;
        if (v == TEXDUMP_MARK_GONE) {
            if (first_gone == UINT32_MAX) first_gone = j;
        } else if (v == 0) {
            *slot = first_gone != UINT32_MAX ? first_gone : j;
            return false;
        }
    }
    *slot = first_gone;
    return false;
}

static void mark_remove(uint64_t k) {
    if (!g_marks_ok) return;
    uint32_t j = mark_home(k);
    for (uint32_t n = 0; n < TEXDUMP_MARK_SLOTS; n++, j = (j + 1) & (TEXDUMP_MARK_SLOTS - 1)) {
        uint64_t v = g_dumped[j];
        if (v == 0) return;
        if (v == k) {
            g_dumped[j] = TEXDUMP_MARK_GONE;
            if (g_mark_n) g_mark_n--;
            return;
        }
    }
}

static void dump_path(char *out, size_t cap, uint64_t key, uint32_t w, uint32_t h, uint32_t fmt) {  // (fmt_name below)
    snprintf(out, cap, "%s/%016llx_%ux%u_%s.png", dump_dir(), (unsigned long long)key, w, h, fmt_name(fmt));
}

// A PNG that starts with its signature and ends with the IEND chunk: what a save writes last, so a file cut
// short (disk full, crash) is not taken for a finished one.
static bool png_complete(const char *path) {
    static const uint8_t sig[8] = {0x89, 'P', 'N', 'G', 0x0d, 0x0a, 0x1a, 0x0a};
    static const uint8_t end[12] = {0, 0, 0, 0, 'I', 'E', 'N', 'D', 0xae, 0x42, 0x60, 0x82};
    SDL_IOStream *io = SDL_IOFromFile(path, "rb");
    if (!io) return false;
    Sint64 n = SDL_GetIOSize(io);
    uint8_t a[8], b[12];
    bool ok = n >= (Sint64)(sizeof a + sizeof end) &&
              SDL_ReadIO(io, a, sizeof a) == sizeof a && !memcmp(a, sig, sizeof sig) &&
              SDL_SeekIO(io, n - (Sint64)sizeof end, SDL_IO_SEEK_SET) >= 0 &&
              SDL_ReadIO(io, b, sizeof end) == sizeof end && !memcmp(b, end, sizeof end);
    SDL_CloseIO(io);
    return ok;
}

// Step 1 of a save: compress to PNG in memory (the pixels, ABGR8888, exactly as vk_save_png does for the
// other callers). Nothing exists on disk yet, so quitting here leaves nothing behind. On success *out is a
// malloc'd buffer of *outn bytes to free with SDL_free().
static bool png_compress(const DumpJob *j, uint8_t **out, size_t *outn) {
    *out = NULL;
    *outn = 0;
    SDL_Surface *s = SDL_CreateSurfaceFrom((int)j->w, (int)j->h, SDL_PIXELFORMAT_ABGR8888, j->px, (int)j->w * 4);
    if (!s) return false;
    SDL_IOStream *io = SDL_IOFromDynamicMem();
    bool ok = io && SDL_SavePNG_IO(s, io, false);
    SDL_DestroySurface(s);
    if (!io) return false;
    if (ok) {
        Sint64 n = SDL_SeekIO(io, 0, SDL_IO_SEEK_END);
        SDL_PropertiesID props = SDL_GetIOProperties(io);
        void *p = SDL_GetPointerProperty(props, SDL_PROP_IOSTREAM_DYNAMIC_MEMORY_POINTER, NULL);
        if (n > 0 && p) {
            SDL_SetPointerProperty(props, SDL_PROP_IOSTREAM_DYNAMIC_MEMORY_POINTER, NULL);  // (steal the buffer)
            *out = (uint8_t *)p;
            *outn = (size_t)n;
        } else ok = false;
    }
    SDL_CloseIO(io);
    if (!ok) { SDL_free(*out); *out = NULL; *outn = 0; }
    return ok;
}

// Step 2: with g_wlock held (by the caller, never together with g_dlock), check we are not quitting, then
// write the compressed PNG under a ".tmp." name and rename it over the final name. false: nothing was left
// (the destination, if any, is untouched) -- either we are quitting, or the write/rename failed.
static bool png_write_atomic(const char *path, const uint8_t *mem, size_t memn) {
#ifdef LARECOMP_TEXDUMP_TEST_HOOK
    if (SDL_GetAtomicInt(&g_hold_write)) {  // (test only: park inside the write, g_wlock held by the caller)
        SDL_SetAtomicInt(&g_parked_write, 1);
        while (SDL_GetAtomicInt(&g_hold_write) && !dump_quitting()) SDL_Delay(2);
        SDL_SetAtomicInt(&g_parked_write, 0);
    }
#endif
    if (dump_quitting()) return false;
    char tmp[1250];
    snprintf(tmp, sizeof tmp, "%s.tmp.%llu", path, (unsigned long long)SDL_GetCurrentThreadID());
    SDL_RemovePath(tmp);
    SDL_IOStream *io = SDL_IOFromFile(tmp, "wb");
    Sint64 wrote = io ? SDL_WriteIO(io, mem, memn) : -1;
    bool ok = wrote == (Sint64)memn;
    if (io) ok = SDL_CloseIO(io) && ok;
    if (!ok) {
        SDL_RemovePath(tmp);
        return false;
    }
    if (!SDL_RenamePath(tmp, path)) {
        SDL_RemovePath(tmp);
        return false;
    }
    return true;
}

static void dump_drop_rest(void) {  // (g_dlock held: frees the queued jobs, nothing saved)
    while (g_qn) {
        free(g_q[g_qhead].px);
        g_q[g_qhead].px = NULL;
        g_qhead = (g_qhead + 1) & (g_qcap - 1);
        g_qn--;
    }
    g_qbytes = 0;
}

static int dump_thread(void *arg) {
    (void)arg;
    SDL_SetCurrentThreadPriority(SDL_THREAD_PRIORITY_LOW);
    for (;;) {
        SDL_LockMutex(g_dlock);
        while (!g_qn && !dump_quitting()) SDL_WaitCondition(g_work, g_dlock);
        if (dump_quitting()) {  // (the exit wait ran out: drop everything queued, without saving)
            dump_drop_rest();
            SDL_UnlockMutex(g_dlock);
            break;
        }
        DumpJob j = g_q[g_qhead];
        g_qhead = (g_qhead + 1) & (g_qcap - 1);
        g_qn--;
        g_qbytes -= (uint64_t)j.w * j.h * 4;
        g_saving = true;
        SDL_UnlockMutex(g_dlock);
#ifdef LARECOMP_TEXDUMP_TEST_HOOK
        // (test only: park here, before any file exists, until the test lets go. This is what makes the
        //  "queue full" scenario deterministic: the thread cannot drain the queue behind the test's back.)
        SDL_LockMutex(g_dlock);
        if (g_hold && !dump_quitting()) {
            g_parked = true;
            SDL_BroadcastCondition(g_work);
            while (g_hold && !dump_quitting()) SDL_WaitCondition(g_work, g_dlock);
            g_parked = false;
        }
        SDL_UnlockMutex(g_dlock);
#endif
        char path[1200];
        dump_path(path, sizeof path, j.key, j.w, j.h, j.fmt);  // (the folder is created here, in this thread)
        // (a finished PNG from another session: leave it alone; an incomplete one is replaced)
        bool saved = png_complete(path);
        if (!saved) {
            uint8_t *mem = NULL;
            size_t memn = 0;
            if (png_compress(&j, &mem, &memn)) {  // (step 1: in memory, no file yet, no lock held)
                SDL_LockMutex(g_wlock);  // (step 2: write lock only, never with g_dlock held)
                saved = png_write_atomic(path, mem, memn);  // (check + write + rename, all under g_wlock)
                SDL_UnlockMutex(g_wlock);
                SDL_free(mem);
            }
        }
        SDL_LockMutex(g_dlock);
        g_saving = false;
        if (!saved) mark_remove(j.key ? j.key : 1);  // (not saved: unmark, it is tried again when it loads again)
        SDL_BroadcastCondition(g_work);  // (texpack_dump_quit and the test's wait look for idle here)
        SDL_UnlockMutex(g_dlock);
        free(j.px);
    }
    SDL_SetAtomicInt(&g_thread_running, 0);
    return 0;
}

static bool dump_thread_start(void) {  // (g_dlock held)
    if (g_thread) return true;
    if (!g_dlock || !g_wlock || !g_work) return false;
    g_thread = SDL_CreateThread(dump_thread, "texdump", NULL);
    if (g_thread) SDL_SetAtomicInt(&g_thread_running, 1);
    static bool atexit_done;
    if (g_thread && !atexit_done) {
        atexit_done = true;
        atexit(texpack_dump_quit);  // (registered after ui_window_init's handler: exits drain before teardown)
    }
    return g_thread != NULL;
}

static void dump_enqueue(uint64_t key, uint32_t w, uint32_t h, uint32_t fmt, uint8_t *px, bool owns) {
    // (px: the game's own copy when owns, else the caller's pixels to copy from. The copy is made BEFORE
    //  taking the lock: memcpy'ing 16 MiB under g_dlock blocked the background thread -- and the second
    //  producer -- for milliseconds. Here the lock only guards a table probe, the queue counters and the
    //  ring slot, all O(1).)
    uint64_t bytes = (uint64_t)w * h * 4, k = key ? key : 1;
    if (!dump_lock_ensure()) {  // (no locks or queue: the caller keeps going)
        if (owns) free(px);
        return;
    }
    uint8_t *copy = px;
    if (!owns) {
        copy = malloc((size_t)(bytes ? bytes : 1));
        if (!copy) return;
        memcpy(copy, px, (size_t)bytes);
    }
    SDL_LockMutex(g_dlock);
    if (dump_quitting()) {
        SDL_UnlockMutex(g_dlock);
        free(copy);
        return;
    }
    uint32_t mark_slot;
    if (mark_probe(k, &mark_slot)) {  // (another enqueue, or already saved: the copy is unneeded)
        SDL_UnlockMutex(g_dlock);
        free(copy);
        return;
    }
    bool fits = (g_qbytes == 0 || g_qbytes + bytes <= TEXDUMP_QUEUE_BYTES) && g_qn < g_qcap;
    if (!fits) {  // (queue full: the game does not wait; not marked, so it is saved the next time it loads)
        bool log_now = false;
        if (!g_overflow_logged) {
            g_overflow_logged = true;
            log_now = true;
        }
        uint64_t used = g_qbytes;
        SDL_UnlockMutex(g_dlock);
        if (log_now)
            LOG("[textures] texture dump queue full (%llu MB of pixels): %016llx_%ux%u not saved this time, it "
                "will be saved the next time it loads\n",
                (unsigned long long)(used >> 20), (unsigned long long)key, w, h);
        free(copy);
        return;
    }
    if (mark_slot != UINT32_MAX && g_mark_n < TEXDUMP_MARK_SLOTS * 7 / 8) { g_dumped[mark_slot] = k; g_mark_n++; }
    g_qbytes += bytes;
    DumpJob *job = &g_q[(g_qhead + g_qn) & (g_qcap - 1)];
    job->key = key;
    job->w = w;
    job->h = h;
    job->fmt = fmt;
    job->px = copy;
    g_qn++;
    if (!dump_thread_start()) {  // (no thread: drop the job and its mark; the caller keeps going either way)
        g_qn--;
        job->px = NULL;
        g_qbytes -= bytes;
        free(copy);
        mark_remove(k);
        SDL_UnlockMutex(g_dlock);
        return;
    }
    SDL_SignalCondition(g_work);
    SDL_UnlockMutex(g_dlock);
}

// Saves level 0 of a texture (RGBA8, tightly packed rows) if dumping is on and it wasn't saved already. The
// pixels are copied into the queue and the call returns at once; texpack_dump_rgba_own() takes ownership of a
// copy the caller already made (the two callers that copy first hand theirs over instead of copying again).
void texpack_dump_rgba(uint64_t key, const uint8_t *rgba, uint32_t w, uint32_t h, uint32_t fmt) {
    if (!settings_tex_dump() || !rgba || w < 4 || h < 4) return;
    dump_enqueue(key, w, h, fmt, (uint8_t *)rgba, false);
}

void texpack_dump_rgba_own(uint64_t key, uint8_t *rgba, uint32_t w, uint32_t h, uint32_t fmt) {
    if (!settings_tex_dump() || !rgba || w < 4 || h < 4) {
        free(rgba);
        return;
    }
    dump_enqueue(key, w, h, fmt, rgba, true);  // (freed by the enqueue, or by the thread)
}

// At exit (registered with atexit when the thread starts, before the other exit handlers): wait up to
// LARECOMP_TEXDUMP_DRAIN_MS for the queue to go idle (nothing queued, nothing being saved -- whatever fits
// in the wait gets saved), then set the atomic g_quitting and take and release g_wlock (with no other lock
// held, so there is no lock order): a write in flight finishes whole, and none starts after, because step 2
// checks g_quitting under g_wlock. If the queue went idle, join the thread; if the wait ran out, do not
// wait for it beyond that: a save in flight is only compressing in memory, and when it finishes it sees
// g_quitting and writes nothing, and queued jobs are dropped unsaved (their pixels freed, nothing
// half-written).
// Idempotent; safe with dumping off (no thread, no folder).
// For the tests (tools/test_texdump.c): whether the dump thread is running, and whether the queue is idle.
bool texdump_thread_alive(void) { return SDL_GetAtomicInt(&g_thread_running) != 0; }
bool texdump_queue_idle(void) {
    if (!g_thread) return true;
    SDL_LockMutex(g_dlock);
    bool idle = g_qn == 0 && !g_saving;
    SDL_UnlockMutex(g_dlock);
    return idle;
}

#ifdef LARECOMP_TEXDUMP_TEST_HOOK
void texdump_test_hold(bool on) {
    if (!dump_lock_ensure()) return;  // (the test sets the hold before the first enqueue starts the thread)
    SDL_LockMutex(g_dlock);
    g_hold = on;
    SDL_BroadcastCondition(g_work);
    SDL_UnlockMutex(g_dlock);
}
bool texdump_test_parked(void) {
    if (!g_thread) return false;
    SDL_LockMutex(g_dlock);
    bool p = g_parked;
    SDL_UnlockMutex(g_dlock);
    return p;
}
void texdump_test_hold_write(bool on) { SDL_SetAtomicInt(&g_hold_write, on ? 1 : 0); }
bool texdump_test_parked_write(void) { return g_thread && SDL_GetAtomicInt(&g_parked_write) != 0; }
#else
void texdump_test_hold(bool on) { (void)on; }
bool texdump_test_parked(void) { return false; }
void texdump_test_hold_write(bool on) { (void)on; }
bool texdump_test_parked_write(void) { return false; }
#endif

struct Sweep { const char *dir; int *n; };
static SDL_EnumerationResult sweep_cb(void *ud, const char *dir, const char *name) {
    struct Sweep *s = ud;
    char full[1400];
    // (only names that carry ".tmp." are temporary files of a save; a ".png" never does)
    if (!strstr(name, ".tmp.")) return SDL_ENUM_CONTINUE;
    snprintf(full, sizeof full, "%s%s", dir, name);
    SDL_RemovePath(full);
    (*s->n)++;
    return SDL_ENUM_CONTINUE;
}

void texpack_dump_quit(void) {
    static bool done;
    if (done) return;
    done = true;
    if (!g_thread) return;
    uint64_t deadline = SDL_GetTicks() + LARECOMP_TEXDUMP_DRAIN_MS;
    SDL_LockMutex(g_dlock);
    while (g_qn > 0 || g_saving) {
        uint64_t now = SDL_GetTicks();
        if (now >= deadline) break;
        uint64_t left = deadline - now;
        SDL_WaitConditionTimeout(g_work, g_dlock, (int)(left > 50 ? 50 : left));
    }
    bool idle = g_qn == 0 && !g_saving;
    if (!idle) {
        unsigned left = g_qn + (g_saving ? 1u : 0u);
        LOG("[textures] texture dump: quit wait ran out, %u texture(s) were not saved\n", left);
    }
    SDL_SetAtomicInt(&g_quitting, 1);
    SDL_BroadcastCondition(g_work);
    SDL_UnlockMutex(g_dlock);
    SDL_LockMutex(g_wlock);  // (a write in flight finishes whole; none starts after: step 2 rechecks under g_wlock)
    SDL_UnlockMutex(g_wlock);
    if (idle) SDL_WaitThread(g_thread, NULL);  // (the thread only has to wake up and leave)
    else SDL_DetachThread(g_thread);           // (it discards its in-memory save and the rest, then leaves)
    g_thread = NULL;
    if (g_tmpdir[0]) {  // (sweep ".tmp." leftovers of saves cut short by the timeout, or by a crash earlier)
        static char dir[1040];
        snprintf(dir, sizeof dir, "%s/", g_tmpdir);
        int n = 0;
        struct Sweep sd = {dir, &n};
        SDL_EnumerateDirectory(dir, sweep_cb, &sd);
        if (n) LOG("[textures] texture dump: removed %d leftover temporary file(s) at exit\n", n);
    }
}




static const char *fmt_name(uint32_t f) {
    static char b[16];
    switch (f) {
    case 0x25: return "rgba8";
    case 0x38: return "rgba8srgb";
    default:
        if (f >= 0x79 && f <= 0x94) {
            static const char *dims[] = {"4x4", "5x4", "5x5", "6x5", "6x6", "8x5", "8x6", "8x8", "10x5", "10x6", "10x8", "10x10", "12x10", "12x12"};
            snprintf(b, sizeof b, "astc%s%s", dims[(f - 0x79) % 14], f >= 0x87 ? "srgb" : "");
            return b;
        }
        snprintf(b, sizeof b, "fmt%x", f);
        return b;
    }
}
