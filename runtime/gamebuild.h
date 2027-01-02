// Builds the game code library (runtime/gamelib.h) on the player's machine, from their own game files: the generator
// (tools/gen.py; shipped frozen as lasgen/) turns exefs/main and exefs/sdk into C, the bundled compiler (zig/) builds
// that into <game_dir>/lasgame.*. The compiled pieces are kept in <game_dir>/.gamebuild: an update compiles only the
// pieces whose generated C changed.
#pragma once
#include <stdbool.h>
#include <stddef.h>

#ifdef __cplusplus
extern "C" {
#endif

typedef struct {
    // now and then, from the calling thread: how far the whole build is (0..1) and what it's doing
    void (*progress)(double fraction, const char *step);
    int jobs;  // compiler processes at once (>= 1)
    bool (*cancelled)(void);  // optional, polled on this thread; completed objects stay reusable
} GameBuildOpts;

// How many compilers to run at once: the CPU's threads, no more than the GB of RAM minus 2 (the start screen's rule),
// and no more than the memory free right now holds. ram_bytes: 0 = unknown; avail_bytes: 0 or less = not known.
int gamebuild_jobs(int threads, long long ram_bytes, long long avail_bytes);
// Physical memory free right now in bytes, or -1 if unknown (e.g. macOS).
long long gamebuild_avail_bytes(void);
// Which waiting piece to compile next: its index in biggest (the size of each one's largest function, in the order
// they came), -1 when n is 0. heavy: how many compiling now have a heavy function; max_heavy: how many may.
int gamebuild_pick(const unsigned long long *biggest, int n, int heavy, int max_heavy);
// How many heavy-function compilers may run at once while other files wait: jobs / 4 (at least 1).
int gamebuild_max_heavy(int jobs);
// Builds it (a few minutes). false: why says what went wrong (details in the log).
bool gamebuild_run(const char *game_dir, const GameBuildOpts *opts, char *why, size_t why_size);
// After a failed gamebuild_run: a helper was killed by a signal (e.g. out of memory); why then says so, for the player.
bool gamebuild_killed(void);
// After a failed gamebuild_run: Windows security settings (Control Flow Guard) stopped the generator (#337).
bool gamebuild_cfg_stopped(void);
// The generator and the compiler are there (shipped builds; a source checkout with tools/venv and clang).
bool gamebuild_available(void);
// The context every [gamebuild] log line carries: "<when>, <jobs> jobs, <free> available" (jobs (given) and the
// free memory left out when unknown). For the [gamebuild] lines written outside gamebuild.c (runtime/main.c,
// runtime/build_cache.cpp).
void gamebuild_context(char *out, size_t n, int jobs);

#ifdef __cplusplus
}
#endif
