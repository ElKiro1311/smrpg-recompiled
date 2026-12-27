// A fatal error, explained to the player: the crash dialog (plat_fatal_notice) says what went wrong in plain words
// and what to do about it; the technical lines (FATAL / signal, backtrace, registers) stay in the log for bug reports.
// Known causes are recognised from what the runtime knows when it stops: the fatal line, where the crash was (the
// game code, LAS Recomp itself, the graphics driver), and the game files.
#include "app_name.h"
#include <stdarg.h>
#include <stdio.h>
#include <stdlib.h>
#include <string.h>
#include <ctype.h>

#include "game_addresses.h"
#include "platform.h"
#include "rt.h"

static char g_line[512];   // the first fatal line (FATAL message / "signal 11 accessing 0x10")
static uint64_t g_pc;      // a crash's host pc (0: a FATAL)
int rt_romfs_files = -1;   // the game's own RomFS files (runtime/services/fs.c; -1: not read yet)
uint64_t rt_romfs_bytes;   // their sizes summed (issue #391: one damaged file, every file there)
int rt_romfs_missing;      // the game's files not found by name and size (#391: a renamed file keeps count and bytes)
int rt_mods_on;            // (SMRPG) mods laid over the game's files (services/fs.c; their files aren't counted above)
enum { ROMFS_FILES = 1934 };  // (SMRPG 1.0.0 and 1.0.1 alike, without the extractor's _filelist.json; launcher.mm counts the same)

void rt_fatal_msg(const char *fmt, ...) {
    char b[512];
    va_list ap;
    va_start(ap, fmt);
    vsnprintf(b, sizeof b, fmt, ap);
    va_end(ap);
    rt_logf("FATAL: %s", b);
    if (!g_line[0]) snprintf(g_line, sizeof g_line, "%s", b);
}

void rt_crash_fault(const char *what, uint64_t fa, uint64_t pc) {
    if (!g_line[0]) snprintf(g_line, sizeof g_line, "%s accessing %#llx", what, (unsigned long long)fa);
    if (!g_pc) g_pc = pc;
}

static bool has(const char *s) { return strstr(g_line, s) != NULL; }

// The Vulkan result a fatal line reports, or 0 (VK_SUCCESS: none): VK_CHECK writes "<call> failed: <code> (...)"
// (vk.h) and vk_wait_seq writes "vkWaitSemaphores: <code> (device lost)" (exec.c). The call sites are lowercase
// ("vkGetSemaphoreCounterValue(...)", "r" for a submission), so the old "VK_"/"Vulkan" checks never saw them.
static long fatal_code(void) {
    const char *p = strstr(g_line, " failed: ");
    if (p) return strtol(p + 9, NULL, 10);
    if (has("device lost") && (p = strstr(g_line, ": -")) != NULL) return strtol(p + 2, NULL, 10);
    return 0;
}

const char *rt_host_fn_name(uint64_t pc, uint64_t *offset);  // runtime/dispatch.c: inside the game code?

static bool contains_nocase(const char *hay, const char *needle) {  // (no strcasestr on Windows)
    for (; *hay; hay++) {
        size_t i = 0;
        while (needle[i] && tolower((unsigned char)hay[i]) == tolower((unsigned char)needle[i])) i++;
        if (!needle[i]) return true;
    }
    return false;
}

// The graphics driver's own code (the crash was inside it, not in LAS Recomp): Vulkan drivers on Windows / Linux,
// Apple's Metal driver
static bool in_gpu_driver(uint64_t pc) {
    char m[512];
    if (!pc || !plat_module_name(pc, m, sizeof m)) return false;
    static const char *const drivers[] = {"nvoglv", "nvgpucomp", "nvwgf", "libnvidia", "amdvlk", "amdxc", "atiumd",
                                          "atig6", "igvk", "igc64", "igd", "libvulkan_radeon", "libvulkan_intel",
                                          "libvulkan_nouveau", "libvulkan_lvp", "libvulkan_virtio", "AGXMetal",
                                          "MTLCompiler", "libLLVM", "radeonsi"};
    for (size_t i = 0; i < sizeof drivers / sizeof *drivers; i++)
        if (contains_nocase(m, drivers[i])) return true;
    return false;
}

// (SMRPG) With mods on, a crash that isn't explained otherwise may come from one of them: the player tries without them
// before reporting it.
static void mods_first(char *what, size_t n) {
    snprintf(what, n, "%d mod%s on: start the game without %s (put _ before a mod's folder name in the mods folder) to "
             "see whether %s this. If it also happens without mods, please report it as a GitHub issue and attach the "
             "log file below. Your progress up to your last save or autosave is safe.", rt_mods_on,
             rt_mods_on == 1 ? " is" : "s are", rt_mods_on == 1 ? "it" : "them",
             rt_mods_on == 1 ? "it causes" : "one of them causes");
}

void rt_crash_explain(char *out, size_t n, const char *log_path) {
    static const char *const report = "Please report it as a GitHub issue and attach the log file below. "
                                      "Your progress up to your last save or autosave is safe.";
    static const char *const whole_log = "Please report it as a GitHub issue and attach the entire lasrecomp.log "
                                         "file below. Your progress up to your last save or autosave is safe.";
    char head[160], what[400];
    const long code = fatal_code();  // (-1/-2: out of memory; -4: the driver stopped or rejected the work)
    if (rt_romfs_files >= 0 && rt_romfs_files < ROMFS_FILES) {
        snprintf(head, sizeof head, "Your game files are incomplete");
        snprintf(what, sizeof what, "" APP_NAME " found %d of the game's %d files, and the game stopped when it needed "
                 "one that's missing. Copy your game files again so none are missing, then set them up again on the "
                 "start screen (Game Files).", rt_romfs_files, (int)ROMFS_FILES);
    } else if (has("doesn't fit its language")) {
        snprintf(head, sizeof head, "Your game files' text has been changed");
        if (rt_mods_on)  // (SMRPG: a translation mod in the mods folder)
            snprintf(what, sizeof what, "The game's text for this language comes from another language (a translation "
                     "patch or mod), and the game stopped at a question it can't show that way. Turn your mods off (put "
                     "_ before a mod's folder name in the mods folder). To play in another language, pick it in "
                     "Settings (Language).");
        else
            snprintf(what, sizeof what, "The game's text for this language comes from another language (a translation "
                     "patch), and the game stopped at a question it can't show that way. Set up unmodified game files on "
                     "the start screen (Game Files). To play in another language, pick it in Settings (Language).");
    } else if (has("built for another version")) {
        snprintf(head, sizeof head, "The game code was built for other game files or another version of " APP_NAME "");
        snprintf(what, sizeof what, "Start " APP_NAME " again: the start screen rebuilds the game code for these game "
                 "files by itself.");
    } else if (has("unsupported version of the game")) {
        snprintf(head, sizeof head, "Wrong version of the game");
        snprintf(what, sizeof what, "" APP_NAME " needs version 1.0.0 or 1.0.1 of the game. Run the setup again with "
                 "one of those.");
    } else if (has("no font for the game's text")) {
        snprintf(head, sizeof head, "No font for the game's text");
        snprintf(what, sizeof what, "Import the Switch fonts in Settings (Game font), or reinstall " APP_NAME " - it "
                 "comes with a font of its own.");
    } else if (rt_romfs_files >= ROMFS_FILES &&
               (rt_romfs_missing > 0 ||
                (game_romfs_bytes(game_version()) && rt_romfs_bytes != game_romfs_bytes(game_version())))) {
        snprintf(head, sizeof head, "Your game files are damaged or changed");
        snprintf(what, sizeof what, "All of the game's files are there, but some don't match the game, and the game "
                 "stopped when it needed one of them. Copy your game files again, then set them up again on the start "
                 "screen (Game Files).");
    } else if (has("get_terminate") || has("uncaught C++ exception")) {  // (the game threw: recompiled code can't
                                                                         // unwind; runtime/hle/warp.c rt_cxa_throw)
        snprintf(head, sizeof head, "The game ran into an error it couldn't recover from");
        if (rt_mods_on) mods_first(what, sizeof what);
        else snprintf(what, sizeof what, "This is a bug in " APP_NAME ", not a problem with your game files or PC. %s", report);
    } else if (in_gpu_driver(g_pc)) {
        snprintf(head, sizeof head, "Your graphics driver crashed");
        snprintf(what, sizeof what, "Update your graphics driver (NVIDIA, AMD or Intel) and try again. If it keeps "
                 "happening, please report it with the log file below.");
    } else if (has("did not finish submission")) {  // (exec.c vk_wait_seq: 10 s without the GPU finishing)
        snprintf(head, sizeof head, "Your graphics stopped responding");
        snprintf(what, sizeof what, "The graphics driver did not finish in time and stopped responding. Try again; if it "
                 "keeps happening, try a lower resolution, with 3D and HD textures off, and close other programs. %s",
                 whole_log);
    } else if (code == -1 || code == -2) {  // (VK_ERROR_OUT_OF_HOST_MEMORY / _OUT_OF_DEVICE_MEMORY: out of memory)
        snprintf(head, sizeof head, "Out of memory");
        snprintf(what, sizeof what, "Close other programs and try again. If it keeps happening, try a lower resolution, "
                 "with 3D and HD textures off. %s", whole_log);
    } else if (code == -4 || has("device lost")) {  // (VK_ERROR_DEVICE_LOST: on AMD Linux any failed submission returns
                                                    // -4, also one that ran out of memory: don't claim the GPU died)
        snprintf(head, sizeof head, "Your graphics stopped");
        snprintf(what, sizeof what, "The graphics driver stopped responding or rejected the job it was given. One known "
                 "cause is running out of graphics memory: try a lower resolution, with 3D and HD textures off, and close "
                 "other programs. %s", whole_log);
    } else if (has(" failed: ")) {  // (another VK_CHECK failure: the driver rejected the work, whatever the code)
        snprintf(head, sizeof head, "Graphics driver error");
        snprintf(what, sizeof what, "The graphics driver rejected the work it was given. %s", whole_log);
    } else if (has("no Vulkan 1.3 device")) {  // (an old card: its last driver may stop at Vulkan 1.2)
        const char *gpu = strstr(g_line, "device: ");  // "<name> only offers Vulkan 1.2" (device.c)
        snprintf(head, sizeof head, "Your graphics card or its driver is too old");
        snprintf(what, sizeof what, "" APP_NAME " needs Vulkan 1.3%s%.*s. Install the newest driver for your card. "
                 "If you already have it, this card can't run the game on Windows.", gpu ? ", but your " : "",
                 gpu ? (int)strcspn(gpu + 8, "\n") : 0, gpu ? gpu + 8 : "");
    } else if (has("vulkan-1.dll is older")) {  // (a 1.3 card with an older Vulkan library: device.c pick_device)
        const char *v = strstr(g_line, "it offers ");  // "it offers Vulkan 1.2" (device.c)
        snprintf(head, sizeof head, "Your Vulkan library is too old");
        snprintf(what, sizeof what, "" APP_NAME " needs Vulkan 1.3, but vulkan-1.dll on your PC%s%.*s. Install the "
                 "newest driver for your graphics card, or the newest Vulkan Runtime, and try again.",
                 v ? " only offers " : " is older than Vulkan 1.3", v ? (int)strcspn(v + 10, "\n") : 0, v ? v + 10 : "");
    } else if (has("VK_") || has("Vulkan") || has("no graphics+present queue")) {
        snprintf(head, sizeof head, "Graphics driver error");
        snprintf(what, sizeof what, "" APP_NAME " needs a graphics driver with Vulkan 1.3: install the latest driver for "
                 "your GPU (NVIDIA, AMD or Intel). If it keeps happening, please report it with the log file below.");
    } else if (has("out of memory") || has("cannot allocate") || has("alloc failed")) {
        snprintf(head, sizeof head, "Out of memory");
        snprintf(what, sizeof what, "Close other programs and try again. If it keeps happening, try a lower resolution, "
                 "with 3D and HD textures off. %s", whole_log);
    } else if (g_pc && rt_host_fn_name(g_pc, NULL)) {
        snprintf(head, sizeof head, "The game crashed");
        if (rt_mods_on) mods_first(what, sizeof what);
        else snprintf(what, sizeof what, "This is a bug in " APP_NAME ", not a problem with your game files or PC. %s", report);
    } else {
        snprintf(head, sizeof head, "" APP_NAME " stopped because of an error");
        if (rt_mods_on) mods_first(what, sizeof what);
        else snprintf(what, sizeof what, "%s", report);
    }
    rt_logf("[crash] %s\n", head);
    if (log_path && *log_path) snprintf(out, n, "%s\n\n%s\n\nLog file:\n%s", head, what, log_path);
    else snprintf(out, n, "%s\n\n%s", head, what);
}
