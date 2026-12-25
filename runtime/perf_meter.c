// (SMRPG) The menu's meter: what the game uses of CPU, GPU, RAM, disk and video memory, measured while it runs. Every
// half second (only when someone asks for it: the menu open, or LARECOMP_LOG_PERF=1 every 2 s in the log):
//  - CPU: the process's CPU time (all its threads) between two samples, as a % of the whole processor;
//  - GPU: the renderer's GPU timer (timestamps on every submit, vulkan/exec.c pace_gpu_ns): the time the GPU spent on
//    the game, as a % of the time and in ms per frame (without AMD's frame generation, which runs on its own queues);
//  - RAM: the process's physical memory (working set);
//  - disk: the bytes read and written by the process, per second;
//  - video memory: what the process uses according to the driver (VK_EXT_memory_budget) and, by kind, that of its
//    textures (vulkan/textures.c vk_vram_by_kind) and that of AMD FSR and its frame generation (what AMD reports).
// The traffic light of each one (green / yellow / red): CPU < 30% / < 60%, GPU < 60% / < 90%, RAM < 25% / < 50% of the
// machine's, disk < 10 / < 100 MB/s, video memory < 60% / < 85% of what the driver allows.
#include <pthread.h>
#include <stdlib.h>
#include <string.h>

#include "hle.h"
#include "perf_meter.h"
#include "pause.h"
#include "platform.h"
#include "settings.h"

int64_t pace_gpu_ns(void);                                  // nvn/vulkan/exec.c (-1: no GPU timer)
uint64_t renderer_present_count(void);                      // nvn/vulkan/device.c
bool vk_vram_budget(uint64_t *usage, uint64_t *budget);     // nvn/vulkan/device.c
void vk_vram_by_kind(uint64_t out[3]);                      // nvn/vulkan/textures.c
uint64_t vk_fsr_vram(void);                                 // nvn/vulkan/vk_fsr.cpp
uint64_t vk_fg_vram(void);                                  // nvn/vulkan/vk_fg.cpp
void renderer_get_scale(float *sx, float *sy);              // nvn/vulkan/textures.c
extern int g_guest_w, g_guest_h;                            // nvn/output_scale.c

static PerfNow now_;
static struct {
    bool have;
    uint64_t t_ns, cpu_ns, io, frames;
    int64_t gpu_ns;
} prev;

// The bases: readings while the game plays, about a second apart (perf_meter_tick). When the game starts to wait
// they are all there is: no frames are presented meanwhile to measure rates against, so perf_meter_freeze builds
// now_ from the last interval played, and while it waits only RAM and VRAM keep being read (once a second: they do
// not need the game to draw). Their times are the game's clock: an interval never spans a wait, which would mix
// the seconds the game stood still into its rates (the frames drawn again for a changed setting are measured alone).
typedef struct {
    bool have;
    uint64_t t_ns, cpu_ns, io, frames;
    int64_t gpu_ns;
    double ram_gb, ram_total_gb;
    int ncpu;
} Base;
static Base base_prev_, base_cur_;
static uint64_t frozen_at;  // the last RAM/VRAM reading while the game waits
// The panel is drawn on the render thread while the game thread makes the game wait, and both measure into now_: a
// drawing's sample still running would put its older copy back over the figures just frozen. One lock for the meter.
static pthread_mutex_t lock_ = PTHREAD_MUTEX_INITIALIZER;

static Base base_read(void) {
    Base b;
    memset(&b, 0, sizeof b);
    PlatProcStats ps;
    b.t_ns = pause_game_ns(), b.frames = renderer_present_count();
    b.gpu_ns = pace_gpu_ns();
    b.have = plat_proc_stats(&ps);
    if (b.have) {
        b.cpu_ns = ps.cpu_ns, b.io = ps.io_read + ps.io_write, b.ncpu = ps.ncpu;
        b.ram_gb = ps.ram_used / 1073741824.0, b.ram_total_gb = ps.ram_total / 1073741824.0;
    }
    return b;
}

static void rates_from(const Base *a, const Base *b, PerfNow *n) {  // (the rates of the interval a -> b)
    double dt = (double)(b->t_ns - a->t_ns) / 1e9;
    n->ok = true;
    n->fps = (double)(b->frames - a->frames) / dt;
    n->ncpu = b->ncpu > 0 ? b->ncpu : 1;
    n->cpu_pct = (double)(b->cpu_ns - a->cpu_ns) / 1e9 / dt / n->ncpu * 100.0;
    n->gpu_known = b->gpu_ns >= 0 && a->gpu_ns >= 0;
    if (n->gpu_known) {
        double g = (double)(b->gpu_ns - a->gpu_ns) / 1e9;
        n->gpu_pct = g / dt * 100.0;
        n->gpu_ms = b->frames > a->frames ? g * 1000.0 / (double)(b->frames - a->frames) : 0;
    }
    n->io_mbs = (double)(b->io - a->io) / 1e6 / dt;
}

static void vram_px(PerfNow *n) {  // (what needs no interval: the driver's video memory, by kind, and the drawn pixels)
    uint64_t use, bud, kinds[3];
    if (vk_vram_budget(&use, &bud)) n->vram_gb = use / 1073741824.0, n->vram_budget_gb = bud / 1073741824.0;
    vk_vram_by_kind(kinds);
    n->vram_targets = kinds[0], n->vram_hd = kinds[1], n->vram_tex = kinds[2];
    n->vram_fsr = vk_fsr_vram(), n->vram_fg = vk_fg_vram();
    float sx = 1, sy = 1;
    renderer_get_scale(&sx, &sy);
    n->px = (double)g_guest_w * sx * (double)g_guest_h * sy / (1920.0 * 1080.0);
}

static void levels(PerfNow *n) {
    n->lv[PM_CPU] = pm_level(n->cpu_pct, 30, 60);
    n->lv[PM_GPU] = n->gpu_known ? pm_level(n->gpu_pct, 60, 90) : PM_OK;
    n->lv[PM_RAM] = n->ram_total_gb > 0 ? pm_level(n->ram_gb / n->ram_total_gb, 0.25, 0.5) : PM_OK;
    n->lv[PM_SSD] = pm_level(n->io_mbs, 10, 100);
    n->lv[PM_VRAM] = n->vram_budget_gb > 0 ? pm_level(n->vram_gb / n->vram_budget_gb, 0.6, 0.85) : PM_OK;
}

// The rates of the last second played, at the reading b: against the last base, or against the one before when b
// comes less than 250 ms after it. After a changed setting the last base is where the wait started, so the interval
// is just the frames drawn again.
static void rates_from_bases(const Base *b, PerfNow *n) {
    if (!b->have || !base_cur_.have) return;
    if (b->t_ns - base_cur_.t_ns >= 250000000ull)
        rates_from(&base_cur_, b, n);
    else if (base_prev_.have && b->t_ns - base_prev_.t_ns >= 250000000ull)
        rates_from(&base_prev_, b, n);
    else if (b->frames > base_cur_.frames && b->t_ns > base_cur_.t_ns) {
        // (too short for the process's CPU and disk times, which move in scheduler ticks; the GPU timer is fine:
        // the frames drawn again for a changed setting, their GPU time and share of those frames)
        n->gpu_known = b->gpu_ns >= 0 && base_cur_.gpu_ns >= 0 && b->gpu_ns >= base_cur_.gpu_ns;
        if (n->gpu_known) {
            double dt = (double)(b->t_ns - base_cur_.t_ns) / 1e9, g = (double)(b->gpu_ns - base_cur_.gpu_ns) / 1e9;
            n->gpu_pct = g / dt * 100.0;
            n->gpu_ms = g * 1000.0 / (double)(b->frames - base_cur_.frames);
        }
    }
}

static void sample(void) {
    PlatProcStats ps;
    uint64_t t = plat_now_ns(), frames = renderer_present_count();
    int64_t gpu = pace_gpu_ns();
    bool ok = plat_proc_stats(&ps);
    PerfNow n = now_;
    // (the panel's first drawing with the pause on: the game is about to wait, or is drawing a changed setting again,
    // so it shows what the wait will: the last second played)
    bool first = !prev.have && g_settings.menu_pause && base_cur_.have;
    if (ok && prev.have && t > prev.t_ns) {
        Base a = {.have = true, .t_ns = prev.t_ns, .cpu_ns = prev.cpu_ns, .io = prev.io,
                  .frames = prev.frames, .gpu_ns = prev.gpu_ns};
        Base b = {.have = true, .t_ns = t, .cpu_ns = ps.cpu_ns, .io = ps.io_read + ps.io_write,
                  .frames = frames, .gpu_ns = gpu, .ncpu = ps.ncpu};
        rates_from(&a, &b, &n);
    } else if (ok && first) {
        Base b = base_read();
        rates_from_bases(&b, &n);
    }
    if (ok) {
        n.ram_gb = ps.ram_used / 1073741824.0;
        n.ram_total_gb = ps.ram_total / 1073741824.0;
    }
    vram_px(&n);
    // (the whole GPU according to Windows, AMD's frame generation included; otherwise, the renderer's timer. Not in that
    // first drawing: the Windows counters are slow to ask, and the game thread, about to make the game wait, would be held
    // up on the meter's lock)
    if (!first) {
        static uint64_t pdh_at;
        static double pdh_pct = -1;
        double v;
        if (!pdh_at || t - pdh_at >= 1000000000ull) {  // (the Windows counters: once per second)
            pdh_at = t;
            if (plat_gpu_usage(&v)) pdh_pct = v;
        }
        n.gpu_pdh = pdh_pct >= 0;
        if (n.gpu_pdh) n.gpu_pct = pdh_pct, n.gpu_known = true;
    }
    levels(&n);
    now_ = n;
    prev.have = ok, prev.t_ns = t, prev.cpu_ns = ps.cpu_ns, prev.io = ps.io_read + ps.io_write, prev.frames = frames;
    prev.gpu_ns = gpu;
}

void perf_meter_tick(void) {
    // (never waits for the lock: a drawing may be measuring, and there is another frame)
    if (pause_held() || pthread_mutex_trylock(&lock_)) return;
    if (!g_settings.menu_pause) base_cur_.have = base_prev_.have = false;  // (nothing to keep with the checkbox off)
    else if (!base_cur_.have || pause_game_ns() - base_cur_.t_ns >= 1000000000ull) {
        Base b = base_read();
        if (b.have) {
            if (base_cur_.have) base_prev_ = base_cur_;
            base_cur_ = b;
        }
    }
    pthread_mutex_unlock(&lock_);
}

void perf_meter_freeze(void) {
    pthread_mutex_lock(&lock_);
    Base b = base_read();
    PerfNow n = now_;
    rates_from_bases(&b, &n);
    if (b.have) n.ram_gb = b.ram_gb, n.ram_total_gb = b.ram_total_gb;
    vram_px(&n);
    levels(&n);
    now_ = n;
    frozen_at = plat_now_ns();
    prev.have = false;  // (a fresh start for the live sampling when the game goes on)
    if (b.have) base_cur_ = b, base_prev_.have = false;
    pthread_mutex_unlock(&lock_);
}

const PerfNow *perf_meter_now(void) {
    pthread_mutex_lock(&lock_);
    // (SMRPG: while the game waits with the panel up, the last second played (perf_meter_freeze); RAM and VRAM do
    // not need the game to draw, so they keep being read once a second)
    if (pause_held()) {
        uint64_t t = plat_now_ns();
        if (t - frozen_at >= 1000000000ull) {
            frozen_at = t;
            PerfNow n = now_;
            PlatProcStats ps;
            if (plat_proc_stats(&ps)) n.ram_gb = ps.ram_used / 1073741824.0, n.ram_total_gb = ps.ram_total / 1073741824.0;
            vram_px(&n);
            levels(&n);
            now_ = n;
        }
    } else {
        uint64_t t = plat_now_ns();
        if (!prev.have || t - prev.t_ns >= 500000000ull) sample();
    }
    pthread_mutex_unlock(&lock_);
    return &now_;
}

// LARECOMP_LOG_PERF=1 (tests: the impact of each setting): one [perf] line every 2 s. From the present
// (vulkan/device.c), on the render thread.
void perf_meter_log_tick(void) {
    static int on = -1;
    static uint64_t last;
    if (on < 0) on = getenv("LARECOMP_LOG_PERF") && atoi(getenv("LARECOMP_LOG_PERF")) != 0;
    if (!on) return;
    uint64_t t = plat_now_ns();
    if (last && t - last < 2000000000ull) return;
    last = t;
    const PerfNow *n = perf_meter_now();
    if (!n->ok) return;
    LOG("[perf] frame %llu %.1f fps cpu %.1f%% gpu %.1f%% %.2f ms/frame ram %.2f GB disk %.1f MB/s vram %.2f/%.2f GB "
        "(targets %.0f MB, HD %.0f MB, textures %.0f MB, fsr %.0f MB, fg %.0f MB) px %.2f\n",
        (unsigned long long)renderer_present_count(), n->fps, n->cpu_pct, n->gpu_pct, n->gpu_ms, n->ram_gb, n->io_mbs,
        n->vram_gb, n->vram_budget_gb, n->vram_targets / 1048576.0, n->vram_hd / 1048576.0, n->vram_tex / 1048576.0,
        n->vram_fsr / 1048576.0, n->vram_fg / 1048576.0, n->px);
}
