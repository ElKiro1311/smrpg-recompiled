// (SMRPG, diagnostics) The flicker recorder, LARECOMP_FLICKER=1: catches something that is wrong for a frame or a few.
//
// A shot or a log line every so often never has the frame that matters. This keeps the last seconds of every frame in
// memory, small (640 x 360): the left eye's image, the right eye's and the window as it is presented (in 2D, the game's
// image and the window), with the list of what was drawn. A thread compares them as they come: a block of the picture
// that changes and within a few frames is back as it was is a flicker (something that moves does not come back). Each
// one goes to build/flicker/: a PNG with the frames around it (one row per frame, from the one before: left eye, right
// eye, window) and a text with where it was and what was drawn differently in the bad frame.
//   - in the window only: the present, the menu's layer or the display's weave;
//   - in one eye only: that eye's images or camera;
//   - in both: the scene itself, as the game or the translation drew it.
// F8 looks at the last seconds again with a finer eye: for a flicker somebody saw and this did not save.
#include "vk_flicker.h"

#include <pthread.h>
#include <stdatomic.h>
#include <stdlib.h>
#include <string.h>
#include <sys/stat.h>
#include <time.h>

#include "../../rt.h"
#include "../stereo.h"
#include "record.h"

#ifdef _WIN32
#include <direct.h>
#define MKDIR(p) _mkdir(p)
#else
#define MKDIR(p) mkdir(p, 0755)
#endif

#define PW 640
#define PH 360
#define PANELS 3
#define FRAME_BYTES ((size_t)PW * PH * 4 * PANELS)
#define CHUNKS 6
#define PER_CHUNK 120
#define NSLOT (CHUNKS * PER_CHUNK)
#define BLK 16
#define BW (PW / BLK)
#define BH (PH / BLK)
#define MAX_GAP 4        // a flicker of up to this many frames
#define MAX_DRAWS 6000
#define MAX_EVENTS 60    // saved, of each kind: in one eye alone (or the window alone), and in both

bool g_flicker;

typedef struct {
    uint64_t frame, seq, ns;
    uint32_t ndraw, skipped;
    float st[STEREO_STATE_N];
    bool eyes;  // both eyes' images are there (else the second panel is empty)
    FlickerDraw *draw;
} Slot;
static Slot slots[NSLOT];
static struct { VkBuffer buf; VmaAllocation mem; uint8_t *ptr; } chunk[CHUNKS];
static struct { VkImage img, small; VmaAllocation mem, smem; } mid[PANELS];
static bool ready, failed;
static uint64_t made;                  // (render thread) frames recorded
static _Atomic uint64_t made_pub;      // ... the thread's view of it: what it reads must not be overwritten meanwhile
static _Atomic uint64_t done;          // frames whose pictures the GPU has written
extern _Atomic int g_flicker_mark;     // (F8: runtime/hle/input.c)
static TexBackend *eye_l, *eye_r;
static float eye_crop[4];
static bool eye_flip;

// The comparing thread reads the slots and their pictures while the render thread writes them: one lock for both.
// The render thread holds it only to fill a slot's header and draws and to hand the frame over (not while the GPU
// copies the picture in); the watcher holds it to look at a frame and to copy the frames it saves out. A frame is
// only looked at once done says the GPU wrote it and made_pub is past it by a margin (still_there), so the lock is
// never the thing that keeps the two apart in time - it makes the sharing defined.
static pthread_mutex_t flk_lock = PTHREAD_MUTEX_INITIALIZER;
static pthread_t flk_thread;
static _Atomic bool flk_stop;          // (vk_flicker_stop) the watcher ends: the game is quitting
static bool flk_thread_on;

static Slot *slot_of(uint64_t n) { return &slots[n % NSLOT]; }
static uint8_t *pix(uint64_t n) { return chunk[n % NSLOT / PER_CHUNK].ptr + (n % NSLOT % PER_CHUNK) * FRAME_BYTES; }

void vk_flicker_draw(const FlickerDraw *d) {
    if (!ready) return;
    pthread_mutex_lock(&flk_lock);
    Slot *s = slot_of(made);
    if (s->draw && s->ndraw < MAX_DRAWS) s->draw[s->ndraw++] = *d;
    if (d->flags & FLK_SKIPPED) s->skipped++;
    pthread_mutex_unlock(&flk_lock);
}
void vk_flicker_eyes(TexBackend *l, TexBackend *r, const float crop[4], bool flip) {
    eye_l = l, eye_r = r, eye_flip = flip;
    memcpy(eye_crop, crop, sizeof eye_crop);
}

// ---------------------------------------------------------------- the comparing thread
static uint32_t block_diff(const uint8_t *a, const uint8_t *b) {  // mean over the block of |dR| + |dG| + |dB|, times 16
    uint32_t s = 0;
    for (int y = 0; y < BLK; y++, a += PW * 4, b += PW * 4)
        for (int x = 0; x < BLK * 4; x++) s += (x & 3) == 3 ? 0 : (uint32_t)abs((int)a[x] - (int)b[x]);
    return s * 16 / (BLK * BLK);
}
static const uint8_t *blk(uint64_t n, int p, int bx, int by) {
    return pix(n) + ((size_t)(p * PH + by * BLK) * PW + (size_t)bx * BLK) * 4;
}
static bool still_there(uint64_t n) { return n + NSLOT > atomic_load(&made_pub) + 8; }

typedef struct {
    uint64_t good;              // the last frame before it
    int gap;                    // how many frames it lasted
    int n[PANELS], x0, y0, x1, y1;  // blocks per panel; where
    uint32_t worst;
    int lone[2];                // blocks of an eye whose place in the other eye did not change at all
} Event;

// The frame after n is the bad one, if some blocks of it are back as in n a few frames later. thr: how big a change.
static bool look(uint64_t n, uint32_t thr, Event *e) {
    memset(e, 0, sizeof *e);
    e->good = n, e->x0 = BW, e->y0 = BH;
    if (!still_there(n)) return false;
    if (slot_of(n)->eyes != slot_of(n + 1)->eyes) return false;
    if (slot_of(n)->ndraw < 60) return false;  // (a movie, a loading screen: films are full of flashes)
    int total = 0;
    for (int p = 0; p < PANELS; p++)
        for (int by = 0; by < BH; by++)
            for (int bx = 0; bx < BW; bx++) {
                const uint8_t *a = blk(n, p, bx, by), *b = blk(n + 1, p, bx, by);
                uint32_t d1 = block_diff(a, b);
                if (d1 < thr) continue;
                for (int g = 1; g <= MAX_GAP; g++) {
                    const uint8_t *c = blk(n + 1 + (uint64_t)g, p, bx, by);
                    uint32_t d3 = block_diff(a, c);
                    if (d3 * 3 > d1 || block_diff(b, c) * 2 < d1) continue;
                    e->n[p]++, total++;
                    if (p < 2 && slot_of(n)->eyes) {
                        // (a thing that moves moves in both eyes, up to 3 blocks apart; what changes in one is a fault)
                        uint32_t o = 0;
                        for (int dx = bx - 3; dx <= bx + 3; dx++) {
                            if (dx < 0 || dx >= BW) continue;
                            uint32_t q = block_diff(blk(n, !p, dx, by), blk(n + 1, !p, dx, by));
                            if (q > o) o = q;
                        }
                        if (o * 4 < d1) e->lone[p]++;
                    }
                    if (g > e->gap) e->gap = g;
                    if (d1 > e->worst) e->worst = d1;
                    if (bx < e->x0) e->x0 = bx;
                    if (by < e->y0) e->y0 = by;
                    if (bx > e->x1) e->x1 = bx;
                    if (by > e->y1) e->y1 = by;
                    break;
                }
            }
    // (the window alone: the FPS counter's digits come and go; a few blocks of it are not enough)
    if (!e->n[0] && !e->n[1] && e->n[2] < 12) return false;
    return total > 0 && still_there(n);
}

typedef struct { Event e; int nf; uint64_t first; uint8_t *px; Slot s[8]; } Saved;
static void drop(Saved *v);  // (below keep)
// (watcher thread, flk_lock held) copies the frames out: every reservation checked; a failure frees what was made
// and answers false (the old code used the NULLs, and leaked the frames already copied on the way out).
static bool keep(const Event *e, Saved *v) {
    v->e = *e, v->first = e->good, v->nf = e->gap + 2;
    // (a pointer copied from another Saved in F8 - top[t] = top[--nt] - may belong to that one: never free a stale one)
    for (int i = 0; i < 8; i++) v->s[i].draw = NULL;
    v->px = malloc(FRAME_BYTES * (size_t)v->nf);
    if (!v->px) return false;
    for (int i = 0; i < v->nf; i++) {
        memcpy(v->px + FRAME_BYTES * (size_t)i, pix(v->first + (uint64_t)i), FRAME_BYTES);
        v->s[i] = *slot_of(v->first + (uint64_t)i);
        v->s[i].draw = malloc(sizeof(FlickerDraw) * (v->s[i].ndraw + 1));
        if (!v->s[i].draw) { drop(v); return false; }
        memcpy(v->s[i].draw, slot_of(v->first + (uint64_t)i)->draw, sizeof(FlickerDraw) * v->s[i].ndraw);
    }
    if (!still_there(v->first)) { drop(v); return false; }
    return true;
}
static void drop(Saved *v) {
    for (int i = 0; i < 8; i++) free(v->s[i].draw), v->s[i].draw = NULL;
    free(v->px);
    v->px = NULL;
}

// The draws of one frame as sorted keys: which draw (what: 0), and how it was drawn (1 the stereo flags, 2 its textures)
typedef struct { uint64_t key; uint32_t i; } Key;
static int key_cmp(const void *a, const void *b) {
    const Key *x = a, *y = b;
    return x->key < y->key ? -1 : x->key > y->key ? 1 : x->i < y->i ? -1 : x->i > y->i;
}
static uint64_t mix(uint64_t h, uint64_t v) { h = (h ^ v) * 0x9E3779B97F4A7C15ull; return h ^ (h >> 29); }
static Key *keys_of(const Slot *s, int what, bool with_eye) {
    Key *k = malloc(sizeof *k * (s->ndraw + 1));
    if (!k) return NULL;
    for (uint32_t i = 0; i < s->ndraw; i++) {
        const FlickerDraw *d = &s->draw[i];
        uint64_t h = mix(mix(mix(1, (uint64_t)d->vs << 32 | d->fs), (uint64_t)d->count << 32 | d->inst), (uint64_t)d->rtw << 16 | d->rth);
        if (with_eye) h = mix(h, d->eye);
        if (what == 1) h = mix(h, (uint64_t)d->flags << 8 | d->patched);
        if (what == 2) h = mix(h, d->tex);
        k[i].key = h, k[i].i = i;
    }
    qsort(k, s->ndraw, sizeof *k, key_cmp);
    return k;
}
static uint32_t count_key(const Key *k, uint32_t n, uint64_t key) {
    uint32_t lo = 0, hi = n, c = 0;
    while (lo < hi) { uint32_t m = (lo + hi) / 2; if (k[m].key < key) lo = m + 1; else hi = m; }
    while (lo < n && k[lo].key == key) lo++, c++;
    return c;
}
static void print_draw(FILE *f, const Slot *s, uint32_t i) {
    const FlickerDraw *d = &s->draw[i];
    fprintf(f, "    #%u eye %d  vs %08x fs %08x (hash %016llx)  %u x %u  target %ux%u  cameras %u%s%s%s%s%s%s\n", i, d->eye, d->vs, d->fs,
            (unsigned long long)d->fs_hash, d->count, d->inst, d->rtw, d->rth, d->patched, d->flags & FLK_SKIPPED ? " SKIPPED" : "",
            d->flags & FLK_REFUSED ? " REFUSED" : "", d->flags & FLK_LEARNED ? " LEARNED" : "", d->flags & FLK_SCREEN ? " screen" : "",
            d->flags & FLK_MIRROR ? " mirror" : "", d->count && !d->patched && (d->flags & FLK_SCREEN) ? " (flat)" : "");
}
// what is in x more often than in y and in z
static int only_in(FILE *f, const char *title, const Slot *x, const Slot *y, const Slot *z, int what, bool with_eye, int max) {
    Key *kx = keys_of(x, what, with_eye), *ky = keys_of(y, what, with_eye), *kz = keys_of(z, what, with_eye);
    if (!kx || !ky || !kz) { free(kx), free(ky), free(kz); return 0; }  // (out of memory: no comparison to print)
    int n = 0;
    for (uint32_t i = 0; i < x->ndraw;) {
        uint32_t c = count_key(kx, x->ndraw, kx[i].key), cy = count_key(ky, y->ndraw, kx[i].key), cz = count_key(kz, z->ndraw, kx[i].key);
        uint32_t m = cy > cz ? cy : cz;
        if (c > m) {
            if (!n) fprintf(f, "  %s\n", title);
            if (n++ < max) print_draw(f, x, kx[i].i);
        }
        i += c;
    }
    if (n > max) fprintf(f, "    ... %d kinds of draws in all\n", n);
    free(kx), free(ky), free(kz);
    return n;
}

static int nsaved, nkind[2];
static void write_event(Saved *v, const char *tag) {
    const Event *e = &v->e;
    char base[96], path[128];
    const char *where = e->n[0] && e->n[1] ? "both" : e->n[0] ? "left" : e->n[1] ? "right" : "window";
    if (!v->s[1].eyes && e->n[0]) where = "2d";
    snprintf(base, sizeof base, "build/flicker/%s%03d_f%llu_%s", tag, ++nsaved, (unsigned long long)v->s[1].frame, where);
    // the frames as rows, the panels side by side; the place framed in the bad ones
    uint32_t w = PW * PANELS, h = PH * (uint32_t)v->nf;
    uint8_t *o = malloc((size_t)w * h * 4);  // (NULL: no PNG, but the .txt below still says what was wrong)
    for (int i = 0; o && i < v->nf; i++)
        for (int p = 0; p < PANELS; p++)
            for (int y = 0; y < PH; y++)
                memcpy(o + (((size_t)(i * PH + y)) * w + (size_t)p * PW) * 4,
                       v->px + FRAME_BYTES * (size_t)i + ((size_t)(p * PH + y) * PW) * 4, PW * 4);
    for (int i = 1; o && i <= e->gap; i++)
        for (int p = 0; p < PANELS; p++) {
            if (!e->n[p]) continue;
            int x0 = p * PW + e->x0 * BLK, x1 = p * PW + (e->x1 + 1) * BLK - 1, y0 = i * PH + e->y0 * BLK, y1 = i * PH + (e->y1 + 1) * BLK - 1;
            for (int x = x0; x <= x1; x++) memcpy(o + ((size_t)y0 * w + x) * 4, "\xff\0\xff\xff", 4), memcpy(o + ((size_t)y1 * w + x) * 4, "\xff\0\xff\xff", 4);
            for (int y = y0; y <= y1; y++) memcpy(o + ((size_t)y * w + x0) * 4, "\xff\0\xff\xff", 4), memcpy(o + ((size_t)y * w + x1) * 4, "\xff\0\xff\xff", 4);
        }
    if (o) {
        for (size_t i = 3; i < (size_t)w * h * 4; i += 4) o[i] = 255;
        snprintf(path, sizeof path, "%s.png", base);
        vk_save_png(path, o, w, h);
        free(o);
    }
    snprintf(path, sizeof path, "%s.txt", base);
    FILE *f = fopen(path, "w");
    if (!f) return;
    fprintf(f, "flicker: %d frame(s) from frame %llu, in: %s\n", e->gap, (unsigned long long)v->s[1].frame, where);
    fprintf(f, "blocks: left %d, right %d, window %d (one eye alone: %d / %d); x %d-%d%%, y %d-%d%% of the picture; strongest %.1f\n", e->n[0], e->n[1], e->n[2], e->lone[0], e->lone[1],
            e->x0 * 100 / BW, (e->x1 + 1) * 100 / BW, e->y0 * 100 / BH, (e->y1 + 1) * 100 / BH, e->worst / 16.0);
    for (int i = 0; i < v->nf; i++) {
        const Slot *s = &v->s[i];
        char t[400];
        stereo_state_text(s->st, t, sizeof t);
        fprintf(f, "frame %llu%s +%.2f ms: %u draws, %u skipped; %s\n", (unsigned long long)s->frame, i && i <= e->gap ? " (bad)" : "",
                i ? (double)(s->ns - v->s[i - 1].ns) / 1e6 : 0.0, s->ndraw, s->skipped, t);
    }
    const Slot *a = &v->s[0], *b = &v->s[1], *c = &v->s[v->nf - 1];
    int n = only_in(f, "drawn in the bad frame, not before or after:", b, a, c, 0, true, 40);
    // (missing: in both neighbours, less often in the bad one)
    Key *ka = keys_of(a, 0, true), *kb = keys_of(b, 0, true), *kc = keys_of(c, 0, true);
    int m = 0;
    if (ka && kb && kc) for (uint32_t i = 0; i < a->ndraw;) {
        uint32_t ca = count_key(ka, a->ndraw, ka[i].key), cb = count_key(kb, b->ndraw, ka[i].key), cc = count_key(kc, c->ndraw, ka[i].key);
        if (cb < ca && cb < cc) {
            if (!m) fprintf(f, "  missing from the bad frame:\n");
            if (m++ < 40) print_draw(f, a, ka[i].i);
        }
        i += ca;
    }
    free(ka), free(kb), free(kc);
    n += m;
    n += only_in(f, "drawn another way (camera, skipped) in the bad frame:", b, a, c, 1, true, 40);
    n += only_in(f, "with other textures in the bad frame (render targets that take turns also show here):", b, a, c, 2, true, 25);
    if (!n) fprintf(f, "  the same draws, drawn the same way, with the same textures: what differs is in their data or on the GPU\n");
    fclose(f);
}

static void *watcher(void *unused) {
    (void)unused;
    uint64_t n = 0;
    uint64_t cool[BH][BW] = {{0}};
    for (;;) {
        struct timespec ts = {0, 2000000};
        if (atomic_load(&flk_stop)) break;  // (vk_flicker_stop: the game is quitting, the thread ends)
        uint64_t d = atomic_load(&done);
        if (atomic_exchange(&g_flicker_mark, 0)) {
            // the last seconds again, anything that comes and goes: the strongest few
            uint64_t from = d > NSLOT - 60 ? d - (NSLOT - 60) : 0;
            Saved top[8] = {{{0}}};
            int nt = 0;
            pthread_mutex_lock(&flk_lock);  // (the frames are read and copied out under the lock, see flk_lock above)
            for (uint64_t i = from; i + MAX_GAP + 2 < d; i++) {
                Event e;
                if (!look(i, 5 * 16, &e)) continue;
                int t = -1;
                if (nt < 8) t = nt++;
                else {
                    for (int k = 0; k < 8; k++) if (t < 0 || top[k].e.worst < top[t].e.worst) t = k;
                    if (top[t].e.worst >= e.worst) continue;
                    drop(&top[t]);
                }
                if (!keep(&e, &top[t])) { drop(&top[t]); if (t == nt - 1) nt--; else top[t] = top[--nt]; }
            }
            pthread_mutex_unlock(&flk_lock);
            LOG("[flicker] F8: %d places that came and went in the last %llu frames saved\n", nt, (unsigned long long)(d - from));
            for (int k = 0; k < nt; k++) write_event(&top[k], "F8_"), drop(&top[k]);
        }
        if (n + MAX_GAP + 2 >= d) {
            nanosleep(&ts, NULL);
            continue;
        }
        if (!still_there(n + 30)) { n = d; continue; }  // (fell behind: from now on)
        Event e;
        bool hit;
        pthread_mutex_lock(&flk_lock);
        hit = look(n, 12 * 16, &e);
        pthread_mutex_unlock(&flk_lock);
        if (hit) {
            // the same place flickering on and on: once every few seconds
            uint64_t now;
            pthread_mutex_lock(&flk_lock);
            now = slot_of(n)->ns;
            pthread_mutex_unlock(&flk_lock);
            bool fresh = false;
            for (int y = e.y0; y <= e.y1; y++) for (int x = e.x0; x <= e.x1; x++) if (now >= cool[y][x]) fresh = true;
            int big = e.n[0] > e.n[1] ? e.n[0] : e.n[1];
            // (the eyes differ, or the window from both: 3D's own doing. In both alike: often the game's, a wipe or a flash)
            int kind = e.lone[0] + e.lone[1] > 0 || (!big && e.n[2]) ? 0 : 1;
            bool save = fresh && nkind[kind] < MAX_EVENTS && (!kind || big >= 12);
            if (save) nkind[kind]++;
            uint64_t bad_frame;
            pthread_mutex_lock(&flk_lock);
            bad_frame = slot_of(n + 1)->frame;
            pthread_mutex_unlock(&flk_lock);
            LOG("[flicker] frame %llu, %d frame(s): left %d right %d window %d blocks (one eye alone: %d / %d), x %d-%d%% y %d-%d%%, strongest %.1f%s%s\n",
                (unsigned long long)bad_frame, e.gap, e.n[0], e.n[1], e.n[2], e.lone[0], e.lone[1], e.x0 * 100 / BW, (e.x1 + 1) * 100 / BW, e.y0 * 100 / BH,
                (e.y1 + 1) * 100 / BH, e.worst / 16.0, !kind ? " ONE SIDE" : "", save ? " (saved)" : "");
            if (save) {
                for (int y = e.y0; y <= e.y1; y++) for (int x = e.x0; x <= e.x1; x++) cool[y][x] = now + 3000000000ull;
                Saved v = {{0}};
                bool kept;
                pthread_mutex_lock(&flk_lock);
                kept = keep(&e, &v);
                pthread_mutex_unlock(&flk_lock);
                if (kept) write_event(&v, "");
                drop(&v);
            }
        }
        n++;
    }
    return NULL;
}

// ---------------------------------------------------------------- the render thread
static bool image_make(VkImage *img, VmaAllocation *mem, VkFormat fmt, uint32_t w, uint32_t h) {
    VkImageCreateInfo ic = {.sType = VK_STRUCTURE_TYPE_IMAGE_CREATE_INFO, .imageType = VK_IMAGE_TYPE_2D, .format = fmt,
                            .extent = {w, h, 1}, .mipLevels = 1, .arrayLayers = 1, .samples = VK_SAMPLE_COUNT_1_BIT,
                            .tiling = VK_IMAGE_TILING_OPTIMAL, .usage = VK_IMAGE_USAGE_TRANSFER_SRC_BIT | VK_IMAGE_USAGE_TRANSFER_DST_BIT};
    VmaAllocationCreateInfo ia = {.usage = VMA_MEMORY_USAGE_AUTO_PREFER_DEVICE};
    return vmaCreateImage(g_vk.vma, &ic, &ia, img, mem, NULL) == VK_SUCCESS;
}
static void start(VkCommandBuffer cb) {
    failed = true;
    for (int p = 0; p < PANELS; p++) {
        // (a blit converts between sRGB and not: the same kind as its source, so that the bytes are the picture's)
        VkFormat sf = p == 2 ? g_vk.win_format : eye_l ? eye_l->format : VK_FORMAT_UNDEFINED;
        VkFormat f = sf == VK_FORMAT_R8G8B8A8_SRGB || sf == VK_FORMAT_B8G8R8A8_SRGB ? VK_FORMAT_R8G8B8A8_SRGB : VK_FORMAT_R8G8B8A8_UNORM;
        if (!image_make(&mid[p].img, &mid[p].mem, f, PW * 2, PH * 2) || !image_make(&mid[p].small, &mid[p].smem, f, PW, PH)) goto out;
        vk_image_init_layout(cb, mid[p].img, VK_IMAGE_ASPECT_COLOR_BIT);
        vk_image_init_layout(cb, mid[p].small, VK_IMAGE_ASPECT_COLOR_BIT);
    }
    for (int i = 0; i < CHUNKS; i++) {
        VkBufferCreateInfo bc = {.sType = VK_STRUCTURE_TYPE_BUFFER_CREATE_INFO, .size = FRAME_BYTES * PER_CHUNK,
                                 .usage = VK_BUFFER_USAGE_TRANSFER_DST_BIT};
        VmaAllocationCreateInfo ba = {.usage = VMA_MEMORY_USAGE_AUTO_PREFER_HOST,
                                      .flags = VMA_ALLOCATION_CREATE_HOST_ACCESS_RANDOM_BIT | VMA_ALLOCATION_CREATE_MAPPED_BIT};
        VmaAllocationInfo bi;
        if (vmaCreateBuffer(g_vk.vma, &bc, &ba, &chunk[i].buf, &chunk[i].mem, &bi) != VK_SUCCESS) goto out;
        chunk[i].ptr = bi.pMappedData;
    }
    for (int i = 0; i < NSLOT; i++) if (!(slots[i].draw = malloc(sizeof(FlickerDraw) * MAX_DRAWS))) goto out;
    MKDIR("build"), MKDIR("build/flicker");
    atomic_store(&flk_stop, false);
    if (pthread_create(&flk_thread, NULL, watcher, NULL)) goto out;  // (joinable: vk_flicker_stop waits for it)
    flk_thread_on = true;
    failed = false, ready = true;
    LOG("[flicker] recording: the last %d frames, what flickers goes to build/flicker/; F8 saves what you just saw\n", NSLOT);
    return;
out:  // (give back whatever was made, so a retry - or the exit - starts clean; the old code leaked it all. The images
    // go through vk_defer_image, not vmaDestroyImage: the ones already made have vk_image_init_layout barriers
    // recorded in this very cb, which is submitted after start() returns; destroying them here would hand the GPU
    // references to dead images. Deferred destruction runs once that submission is done.)
    for (int i = 0; i < NSLOT; i++) free(slots[i].draw), slots[i].draw = NULL;
    for (int i = 0; i < CHUNKS; i++)
        if (chunk[i].buf) vmaDestroyBuffer(g_vk.vma, chunk[i].buf, chunk[i].mem), chunk[i].buf = VK_NULL_HANDLE, chunk[i].mem = VK_NULL_HANDLE, chunk[i].ptr = NULL;
    for (int p = 0; p < PANELS; p++) {
        if (mid[p].img) vk_defer_image(mid[p].img, mid[p].mem), mid[p].img = VK_NULL_HANDLE, mid[p].mem = VK_NULL_HANDLE;
        if (mid[p].small) vk_defer_image(mid[p].small, mid[p].smem), mid[p].small = VK_NULL_HANDLE, mid[p].smem = VK_NULL_HANDLE;
    }
    LOG("[flicker] not recording: out of memory\n");
}

// Quitting (device.c backend_quit, before the GPU and the libraries go): the watcher ends and is waited for, so no
// thread reads the slots or the pictures while the process tears down. Once; harmless without the recorder.
void vk_flicker_stop(void) {
    atomic_store(&flk_stop, true);
    if (flk_thread_on) pthread_join(flk_thread, NULL), flk_thread_on = false;
}

static void blit(VkCommandBuffer cb, VkImage src, VkImageLayout sl, const int32_t s[4], VkImage dst, const int32_t d[4]) {
    VkImageBlit b = {.srcSubresource = {VK_IMAGE_ASPECT_COLOR_BIT, 0, 0, 1}, .dstSubresource = {VK_IMAGE_ASPECT_COLOR_BIT, 0, 0, 1},
                     .srcOffsets = {{s[0], s[1], 0}, {s[2], s[3], 1}}, .dstOffsets = {{d[0], d[1], 0}, {d[2], d[3], 1}}};
    rec_CmdBlitImage(cb, src, sl, dst, VK_IMAGE_LAYOUT_GENERAL, 1, &b, VK_FILTER_LINEAR);
}

// Between the window image's rendering and the present: its layout is COLOR_ATTACHMENT_OPTIMAL. The pictures go through
// one of twice the size, so that 4K is not sampled a pixel in six (which would flicker by itself).
void vk_flicker_frame(VkCommandBuffer cb, VkImage win, VkExtent2D ext) {
    static int asked = -1;
    if (asked < 0) { const char *e = getenv("LARECOMP_FLICKER"); asked = e ? atoi(e) : 0; g_flicker = asked != 0; }
    if (!asked || failed) return;
    extern uint64_t renderer_exec_frame(void);
    if (renderer_exec_frame() < (uint64_t)asked) return;  // (tests: LARECOMP_FLICKER=<frame to start at>)
    if (!ready) { start(cb); return; }
    pthread_mutex_lock(&flk_lock);  // (the slot's header and the hand-over; the GPU copy below runs unlocked:
    // the watcher only looks at frames done has passed, which this frame is not yet)
    Slot *s = slot_of(made);
    s->frame = renderer_exec_frame(), s->seq = vk_pending_seq(), s->ns = plat_now_ns(), s->eyes = eye_r != NULL;
    stereo_state(s->st);
    pthread_mutex_unlock(&flk_lock);
    VkImageMemoryBarrier2 ib = {.sType = VK_STRUCTURE_TYPE_IMAGE_MEMORY_BARRIER_2, .srcStageMask = VK_PIPELINE_STAGE_2_ALL_COMMANDS_BIT,
                                .srcAccessMask = VK_ACCESS_2_MEMORY_WRITE_BIT, .dstStageMask = VK_PIPELINE_STAGE_2_ALL_COMMANDS_BIT,
                                .dstAccessMask = VK_ACCESS_2_MEMORY_READ_BIT | VK_ACCESS_2_MEMORY_WRITE_BIT,
                                .oldLayout = VK_IMAGE_LAYOUT_COLOR_ATTACHMENT_OPTIMAL, .newLayout = VK_IMAGE_LAYOUT_TRANSFER_SRC_OPTIMAL,
                                .image = win, .subresourceRange = {VK_IMAGE_ASPECT_COLOR_BIT, 0, 1, 0, 1},
                                .srcQueueFamilyIndex = VK_QUEUE_FAMILY_IGNORED, .dstQueueFamilyIndex = VK_QUEUE_FAMILY_IGNORED};
    VkDependencyInfo di = {.sType = VK_STRUCTURE_TYPE_DEPENDENCY_INFO, .imageMemoryBarrierCount = 1, .pImageMemoryBarriers = &ib};
    rec_CmdPipelineBarrier2(cb, &di);
    vk_full_barrier(cb);
    TexBackend *eye[2] = {eye_l, eye_r ? eye_r : eye_l};
    for (int p = 0; p < 2; p++) {
        TexBackend *b = eye[p];
        if (!b || !b->image || b->samples != 1 || !(b->aspect & VK_IMAGE_ASPECT_COLOR_BIT)) continue;
        // (Dynamic resolution: the contents are the top-left part of the image)
        float w = (float)b->width, h = (float)b->height;
        if (b->scalable && b->ax > 0 && b->ay > 0) w *= b->sx / b->ax, h *= b->sy / b->ay;
        int32_t s4[4] = {(int32_t)(eye_crop[0] * w), (int32_t)(eye_crop[1] * h), (int32_t)((eye_crop[0] + eye_crop[2]) * w),
                         (int32_t)((eye_crop[1] + eye_crop[3]) * h)};
        blit(cb, b->image, VK_IMAGE_LAYOUT_GENERAL, s4, mid[p].img, (int32_t[4]){0, eye_flip ? PH * 2 : 0, PW * 2, eye_flip ? 0 : PH * 2});
    }
    blit(cb, win, VK_IMAGE_LAYOUT_TRANSFER_SRC_OPTIMAL, (int32_t[4]){0, 0, (int32_t)ext.width, (int32_t)ext.height}, mid[2].img,
         (int32_t[4]){0, 0, PW * 2, PH * 2});
    vk_full_barrier(cb);
    for (int p = 0; p < PANELS; p++)
        blit(cb, mid[p].img, VK_IMAGE_LAYOUT_GENERAL, (int32_t[4]){0, 0, PW * 2, PH * 2}, mid[p].small, (int32_t[4]){0, 0, PW, PH});
    vk_full_barrier(cb);
    for (int p = 0; p < PANELS; p++) {
        VkBufferImageCopy rg = {.bufferOffset = (made % NSLOT % PER_CHUNK) * FRAME_BYTES + (size_t)p * PW * PH * 4,
                                .imageSubresource = {VK_IMAGE_ASPECT_COLOR_BIT, 0, 0, 1}, .imageExtent = {PW, PH, 1}};
        rec_CmdCopyImageToBuffer(cb, mid[p].small, VK_IMAGE_LAYOUT_GENERAL, chunk[made % NSLOT / PER_CHUNK].buf, 1, &rg);
    }
    vk_full_barrier(cb);
    ib.oldLayout = VK_IMAGE_LAYOUT_TRANSFER_SRC_OPTIMAL, ib.newLayout = VK_IMAGE_LAYOUT_COLOR_ATTACHMENT_OPTIMAL;
    rec_CmdPipelineBarrier2(cb, &di);
    pthread_mutex_lock(&flk_lock);
    made++;
    atomic_store(&made_pub, made);
    slot_of(made)->ndraw = slot_of(made)->skipped = 0;  // the next frame's draws go there
    pthread_mutex_unlock(&flk_lock);
    uint64_t dn = atomic_load(&done), cs = vk_completed_seq();
    while (dn < made && slot_of(dn)->seq <= cs) {
        vmaInvalidateAllocation(g_vk.vma, chunk[dn % NSLOT / PER_CHUNK].mem, (dn % NSLOT % PER_CHUNK) * FRAME_BYTES, FRAME_BYTES);
        dn++;
    }
    atomic_store(&done, dn);
}
