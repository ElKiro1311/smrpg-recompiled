// The slow-frame log (runtime/nvn/slowframe.c) against an invented series of frames: no game files, no window.
// Build + run: tools/test_slow_frame_log.py, which compares the log's lines (stderr). Time is the test's own. The
// threads are read on the log's thread: each frame here waits for it (slow_flush), except where it is made to stall.
#include <stdbool.h>
#include <stdint.h>
#include <stdio.h>
#include <stdlib.h>
#include <string.h>
#include <time.h>

#include "../runtime/nvn/slowframe.h"

// ---- what slowframe.c reads
static uint64_t t_ns = 100000000000ull, presents, gpu_ns, present_ns, cpu_ns;
static bool battle;
volatile uint64_t g_vsync_period_ns = 16666666;  // (hle/vi.c at 60)
__thread uint64_t g_rq_wait_ns, g_blocked_ns, g_present_ns;
uint64_t plat_now_ns(void) { return t_ns; }
uint64_t rq_render_cpu_ns(void) { return 0; }
uint64_t rq_render_longest(const char **what) { (void)what; return 0; }
uint64_t renderer_present_count(void) { return presents; }
bool rt_battle_vsync_60(void) { return battle; }
void renderer_slow_counters(uint64_t *submits, uint64_t *gpu, uint64_t *present, uint64_t *imports) {
    *submits = 0, *gpu = gpu_ns, *present = present_ns, *imports = 0;
}
ShaderInfo *maxwell_translate(const uint8_t *code, size_t max_size, int stage, const ShaderKey *key) {
    (void)code, (void)max_size, (void)stage, (void)key;
    return NULL;
}
static int stall, reads;  // (atomic) the reader is held inside its read; reads started
static void nap(void) {
    struct timespec ms = {0, 1000000};
    nanosleep(&ms, NULL);
}
int kernel_top_threads(SlowThread *top, int n) {
    __atomic_add_fetch(&reads, 1, __ATOMIC_SEQ_CST);
    while (__atomic_load_n(&stall, __ATOMIC_SEQ_CST)) nap();
    static const SlowThread t[3] = {{"UnityMain", 12000000}, {"Loading.AsyncRead", 4000000}, {"Job.Worker 1", 1000000}};
    if (n > 3) n = 3;
    memcpy(top, t, (size_t)n * sizeof *t);
    return n;
}

// one presented frame, ms after the one before it; in it: 2 ms of GPU wait, 1 of screen wait, 3 in the present call
// and 5 of the game thread's CPU
static void present(double ms) {
    t_ns += (uint64_t)(ms * 1e6), presents++;
    gpu_ns += 2000000, present_ns += 3000000, cpu_ns += 5000000;
    slow_note_screen_wait(1000000);
    slow_frame_present(t_ns, cpu_ns);
}
static void frame(double ms) {
    present(ms);
    slow_flush();
}
static void check_at(int ok, int line) {
    if (!ok) { fprintf(stderr, "check failed at line %d\n", line); exit(1); }
}
#define check(x) check_at(x, __LINE__)
static void normal(int n) { while (n--) frame(1000.0 / 60); }
static void step(const char *what) { fprintf(stderr, "-- %s\n", what); }

int main(void) {
    step("start");
    frame(0);
    check(!slow_scene_loading(t_ns));  // (pause.c: no scene asked for yet, the game may be held)
    slow_note_scene("d01f1b", t_ns);
    check(slow_scene_loading(t_ns + 1000000) && !slow_scene_loading(t_ns + 3000000000ull));
    step("normal");
    normal(200);
    frame(24);
    step("30 ms playing");
    frame(30);
    normal(10);
    step("another scene: 40 ms, then 60 ms");
    slow_note_scene("Assets/Scenes/d02f1a.unity", t_ns);
    frame(40);
    frame(60);
    normal(200);
    step("a battle");
    slow_note_scene("btld02", t_ns);  // (its background: the map stays)
    slow_note_battle(12);
    battle = true;
    normal(200);
    frame(30);
    step("the battle ends");
    battle = false;
    normal(1);
    step("190 ms");
    frame(190);
    normal(3700);  // (the minute of lines ends)
    step("25 slow frames in a row");
    for (int i = 0; i < 25; i++) frame(30);
    normal(3700);
    step("120 FPS aimed at: 13 ms");
    g_vsync_period_ns = 8333333;
    frame(13);
    g_vsync_period_ns = 16666666;
    // no frame waits for the threads' reader, however long it takes: here it stops in the middle of a read while three
    // slow frames go by (if one waited for it, this would never end)
    step("the reader stalled");
    int before = __atomic_load_n(&reads, __ATOMIC_SEQ_CST);
    __atomic_store_n(&stall, 1, __ATOMIC_SEQ_CST);
    present(30);  // (the reader takes this one; with LARECOMP_SLOW_FRAME_MS=0 there is none)
    const char *off = getenv("LARECOMP_SLOW_FRAME_MS");
    while ((!off || strcmp(off, "0")) && __atomic_load_n(&reads, __ATOMIC_SEQ_CST) == before) nap();
    present(31);  // (this one waits for it)
    present(32);  // (and then has to go without its threads)
    __atomic_store_n(&stall, 0, __ATOMIC_SEQ_CST);
    slow_flush();
    step("a wait with the settings panel up: 10 s, then a 30 ms frame");
    slow_note_stopped();
    frame(10000);
    frame(30);
    step("a collection");
    slow_note_gc(12400000, "leaving battle");
    step("the screen, per window of the fps line: 25 waits of 40 ms");
    slow_screen_text();
    for (int i = 0; i < 25; i++) slow_note_screen_wait(40000000);
    fprintf(stderr, "%s\n", slow_screen_text());
    fprintf(stderr, "%s\n", slow_screen_text());
    return 0;
}
