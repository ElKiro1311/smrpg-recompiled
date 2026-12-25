// (SMRPG, issue #37) The machine's, this process's and an AMD GPU's memory as Linux tells it, for the log's memory photo
// (nvn/vulkan/device.c vk_log_memory) and the menu's meter (platform/linux.c plat_proc_stats). The folders are arguments
// so that tools/test_mem_log.py can hand it folders of its own: plain C, nothing in it is Linux only.
#pragma once
#include <stddef.h>
#include <stdint.h>

// The number after "<key>:" at the start of a line of path (/proc/meminfo, /proc/self/status, /proc/self/io), in bytes
// where it says kB; with a NULL key, the number that is the file's first line (/sys). -1: no file, no such line, or not
// a number.
int64_t mem_info_value(const char *path, const char *key);

// One line for the log: "RAM 15937 MB, available 8120 MB, this process 2100 MB; card0 VRAM 900/8192 MB, GTT 512/7968 MB",
// from <proc>/meminfo, <proc>/self/status and <drm>/card<n>/device/mem_info_{vram,gtt}_{used,total} (amdgpu). What isn't
// there is left out. Returns the length written (0: nothing to say).
size_t mem_info_line(char *out, size_t size, const char *proc, const char *drm);
