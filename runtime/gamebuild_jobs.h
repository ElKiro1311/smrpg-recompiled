// How many game-code compilers to run at once (issues #38, #39). Shared by runtime/gamebuild.c (Linux/macOS setup and
// --build-game) and tools/installer/installer.c (Windows installer and builder\prepare.exe).
// A thread and 768 MB free each. Measured building the game's 1058 files with 13 compilers at once (16 threads, 10 GB,
// -g0): half of them stay under 200 MB and 99% under 850 MB, one takes 2.6 GB, and all of them with the generator
// never passed 5.7 GB (some 450 MB a job) with jobs / 4 heavy at once; 6.0 GB with jobs / 3. A PC with memory to spare
// gets as many as before.
#pragma once

#define GAMEBUILD_JOB_BYTES (768ll << 20)

static inline int gamebuild_calc_jobs(int threads, long long ram_bytes, long long avail_bytes) {
    int ram_gb = ram_bytes > 0 ? (int)(ram_bytes >> 30) : 4;
    int jobs = threads < 1 ? 1 : threads;
    if (jobs > ram_gb - 2) jobs = ram_gb - 2 > 1 ? ram_gb - 2 : 1;
    if (avail_bytes > 0 && avail_bytes / GAMEBUILD_JOB_BYTES < jobs)
        jobs = avail_bytes >= GAMEBUILD_JOB_BYTES ? (int)(avail_bytes / GAMEBUILD_JOB_BYTES) : 1;
    return jobs;
}
