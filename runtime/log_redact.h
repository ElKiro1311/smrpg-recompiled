// What a player attaches to a report is public: nothing written to a log carries their account's name. The user's home
// folder comes out as %USERPROFILE% (~ on Linux and macOS), and the account name as a folder of any other path (the
// profile moved to another drive, /run/media/<name>) as %USERNAME% ($USER). The rest of the path stays. Only logs:
// what the player reads on screen keeps the real path.
//
// Everything that writes a path to a log goes through here: rt_logf (LOG) and rt_outf in place of fprintf and printf,
// rt_redact_str before a write of its own, rt_redact_file over the log a child process wrote.
#pragma once
#include <stdarg.h>
#include <stddef.h>
#include <stdio.h>

#ifdef __cplusplus
extern "C" {
#endif

#if defined(__GNUC__) && !defined(__cplusplus)
#define RT_PRINTF(a, b) __attribute__((format(printf, a, b)))
#else
#define RT_PRINTF(a, b)
#endif

// Reads the home folder and the account name, once. Called at the start, before the crash handler: what follows
// neither allocates nor takes a lock.
void rt_redact_init(void);

// printf to stderr and to stdout, redacted: one write per line, as before
void rt_logf(const char *fmt, ...) RT_PRINTF(1, 2);
void rt_vlogf(const char *fmt, va_list ap);
void rt_outf(const char *fmt, ...) RT_PRINTF(1, 2);

// in, redacted into out (cut to cap, always terminated); returns its length
size_t rt_redact_str(char *out, size_t cap, const char *in);

// A log that a child process wrote itself, rewritten in place once it has ended (nothing to do: left alone)
void rt_redact_file(const char *path);

// (tools/test_log_privacy.py: these folders and names instead of this PC's, with Windows' or POSIX's marks)
void rt_redact_setup(const char *const *homes, const char *const *names, int posix);

#ifdef __cplusplus
}
#endif
