// The texture-dump test's own header (tools/test_texdump.c): what runtime/nvn/vulkan/texpack.c exports
// for the dump, and nothing else. texpack.c itself is compiled with -DSDL_MAIN_HANDLED and the fakes in
// tools/test_texdump.c (settings switches, data root, vk_save_png) linked beside it.
#pragma once
#include <stdbool.h>
#include <stdint.h>

void texpack_dump_rgba(uint64_t key, const uint8_t *rgba, uint32_t w, uint32_t h, uint32_t fmt);
void texpack_dump_rgba_own(uint64_t key, uint8_t *rgba, uint32_t w, uint32_t h, uint32_t fmt);
void texpack_dump_quit(void);
bool texdump_thread_alive(void);   // (texpack.c: 1 while the dump thread runs)
bool texdump_queue_idle(void);     // (texpack.c: 1 when nothing is queued or being saved)
void texdump_test_hold(bool on);        // (test hook, small build only: park the dump thread before it saves)
bool texdump_test_parked(void);         // (test hook: 1 while the dump thread is parked by the hold)
void texdump_test_hold_write(bool on);  // (test hook, small build only: park inside the write, write lock held)
bool texdump_test_parked_write(void);   // (test hook: 1 while the dump thread is parked inside the write)
uint64_t texpack_key(const uint8_t *data, uint32_t row_bytes, uint32_t nrows, uint64_t pitch, uint32_t w, uint32_t h,
                     uint32_t fmt);
