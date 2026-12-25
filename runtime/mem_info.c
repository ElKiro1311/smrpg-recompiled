// (SMRPG, issue #37) runtime/mem_info.h
#include <stdarg.h>
#include <stdbool.h>
#include <stdio.h>
#include <string.h>

#include "mem_info.h"

// Digits after blanks, then nothing or " kB": anything else on the line and it is not the number asked for.
static int64_t number(const char *s) {
    while (*s == ' ' || *s == '\t') s++;
    if (*s < '0' || *s > '9') return -1;
    int64_t v = 0;
    for (; *s >= '0' && *s <= '9'; s++) {
        if (v > (INT64_MAX - 9) / 10) return -1;
        v = v * 10 + (*s - '0');
    }
    while (*s == ' ' || *s == '\t') s++;
    if (s[0] == 'k' && s[1] == 'B') {
        if (v > INT64_MAX / 1024) return -1;
        v *= 1024;
        s += 2;
    }
    while (*s == ' ' || *s == '\t' || *s == '\r' || *s == '\n') s++;
    return *s ? -1 : v;
}

int64_t mem_info_value(const char *path, const char *key) {
    FILE *f = fopen(path, "r");
    if (!f) return -1;
    char line[256];
    size_t k = key ? strlen(key) : 0;
    int64_t v = -1;
    bool start = true;  // (a line longer than the buffer comes in pieces: only the first can hold a key)
    while (fgets(line, sizeof line, f)) {
        bool first = start;
        start = strchr(line, '\n') != NULL;
        if (!first) continue;
        if (!key) { v = number(line); break; }
        if (!strncmp(line, key, k) && line[k] == ':') { v = number(line + k + 1); break; }
    }
    fclose(f);
    return v;
}

// Appends to out, never past its end.
static void add(char *out, size_t size, size_t *n, const char *fmt, ...) {
    va_list a;
    va_start(a, fmt);
    int w = vsnprintf(out + *n, size - *n, fmt, a);
    va_end(a);
    if (w > 0) *n += (size_t)w < size - *n ? (size_t)w : size - *n - 1;
}

size_t mem_info_line(char *out, size_t size, const char *proc, const char *drm) {
    if (!size) return 0;
    out[0] = 0;
    size_t n = 0;
    char path[512];
    static const struct { const char *file, *key, *name; } host[] = {
        {"meminfo", "MemTotal", "RAM"}, {"meminfo", "MemAvailable", "available"}, {"self/status", "VmRSS", "this process"}};
    for (int i = 0; i < 3; i++) {
        snprintf(path, sizeof path, "%s/%s", proc, host[i].file);
        int64_t v = mem_info_value(path, host[i].key);
        if (v >= 0) add(out, size, &n, "%s%s %lld MB", n ? ", " : "", host[i].name, (long long)(v >> 20));
    }
    static const char *const mem[2][2] = {{"vram", "VRAM"}, {"gtt", "GTT"}};
    for (int card = 0; card < 64; card++) {  // (amdgpu alone has these files)
        bool named = false;
        for (int m = 0; m < 2; m++) {
            int64_t v[2];  // used, total
            for (int k = 0; k < 2; k++) {
                snprintf(path, sizeof path, "%s/card%d/device/mem_info_%s_%s", drm, card, mem[m][0], k ? "total" : "used");
                v[k] = mem_info_value(path, NULL);
            }
            if (v[0] < 0 && v[1] < 0) continue;
            if (named) add(out, size, &n, ", ");
            else add(out, size, &n, "%scard%d ", n ? "; " : "", card);
            named = true;
            long long used = (long long)(v[0] >> 20), total = (long long)(v[1] >> 20);
            if (v[0] >= 0 && v[1] >= 0) add(out, size, &n, "%s %lld/%lld MB", mem[m][1], used, total);
            else add(out, size, &n, "%s %lld MB %s", mem[m][1], v[0] >= 0 ? used : total, v[0] >= 0 ? "used" : "total");
        }
    }
    return n;
}
