// The user's home folder and account name, out of every log (runtime/log_redact.h). Also compiled into the installer
// and the game builder (tools/installer/*, by #include), so it only needs the system's libraries.
//
// The names are read once (rt_redact_init) into fixed tables; matching allocates nothing and takes no lock, so it is
// safe in the crash handler. A line with no '/' or '\' cannot hold a path and is written as it is.
#include <stdbool.h>
#include <stdint.h>
#include <stdlib.h>
#include <string.h>

#include "log_redact.h"

#ifdef _WIN32
#include <windows.h>
#include <shlobj.h>
#else
#include <pthread.h>
#include <pwd.h>
#include <unistd.h>
#endif

// ---- the patterns: one unit per character of a folder or of a name
#define MAX_UNITS 160
#define MAX_PATTERNS 48

// lo and up: the two cases ('/' stands for a run of separators). ansi, oem: the same in the system's code pages, which
// is what a program that is not UTF-8 writes (0: none; two bytes as lead << 8 | trail).
typedef struct { uint32_t lo, up; uint16_t ansi[2], oem[2]; } RedactUnit;
// parent: of a home folder, the units up to its last separator (the rest is its last component)
typedef struct { int n, parent; RedactUnit u[MAX_UNITS]; } RedactPattern;

static RedactPattern g_homes[MAX_PATTERNS], g_names[MAX_PATTERNS];
static int g_nhomes, g_nnames;
static bool g_starts[256];  // (the bytes a home folder can start with: a line is looked at only there)
static const char *g_home_mark = "~", *g_name_mark = "$USER";
static int g_ready;  // (the tables are complete: set last, for a first line written by two threads at once)

static bool is_sep(char c) { return c == '/' || c == '\\'; }
static bool is_alpha(char c) { return (c >= 'a' && c <= 'z') || (c >= 'A' && c <= 'Z'); }
static bool is_digit(char c) { return c >= '0' && c <= '9'; }

// One UTF-8 character; bytes that are not UTF-8 count one by one
static size_t decode(const char *s, size_t n, uint32_t *cp) {
    const unsigned char *p = (const unsigned char *)s;
    int len = p[0] < 0x80 ? 1 : (p[0] & 0xE0) == 0xC0 ? 2 : (p[0] & 0xF0) == 0xE0 ? 3 : (p[0] & 0xF8) == 0xF0 ? 4 : 0;
    if (len > 1 && (size_t)len <= n) {
        uint32_t c = p[0] & (0x7Fu >> len);
        int i = 1;
        while (i < len && (p[i] & 0xC0) == 0x80) c = c << 6 | (p[i++] & 0x3F);
        if (i == len) return *cp = c, (size_t)len;
    }
    return *cp = p[0], (size_t)1;
}

static uint32_t fold(uint32_t c, bool up) {
#ifdef _WIN32
    if (c < 0x10000) {
        wchar_t w = (wchar_t)c;
        if (up) CharUpperBuffW(&w, 1);
        else CharLowerBuffW(&w, 1);
        return w;
    }
    return c;
#else
    // (ASCII and Latin-1: Linux and macOS paths keep their case anyway)
    if (up) return (c >= 'a' && c <= 'z') || (c >= 0xE0 && c <= 0xFE && c != 0xF7) ? c - 32 : c;
    return (c >= 'A' && c <= 'Z') || (c >= 0xC0 && c <= 0xDE && c != 0xD7) ? c + 32 : c;
#endif
}

#ifdef _WIN32
static UINT g_ansi, g_oem;
static uint16_t in_page(UINT page, uint32_t c) {
    if (!page || page == CP_UTF8 || c < 0x80 || c >= 0x10000) return 0;
    wchar_t w = (wchar_t)c;
    unsigned char b[8];
    BOOL missing = FALSE;
    int n = WideCharToMultiByte(page, WC_NO_BEST_FIT_CHARS, &w, 1, (char *)b, sizeof b, NULL, &missing);
    if (missing || n < 1 || n > 2) return 0;
    return n == 1 ? b[0] : (uint16_t)(b[0] << 8 | b[1]);
}
#endif

static void compile(RedactPattern *p, const char *s) {
    size_t n = strlen(s), i = 0;
    p->n = 0;
    while (i < n && p->n < MAX_UNITS) {
        RedactUnit *u = &p->u[p->n++];
        memset(u, 0, sizeof *u);
        if (is_sep(s[i])) {
            u->lo = u->up = '/';
            while (i < n && is_sep(s[i])) i++;
            continue;
        }
        uint32_t c;
        i += decode(s + i, n - i, &c);
        u->lo = fold(c, false), u->up = fold(c, true);
#ifdef _WIN32
        u->ansi[0] = in_page(g_ansi, u->lo), u->ansi[1] = in_page(g_ansi, u->up);
        u->oem[0] = in_page(g_oem, u->lo), u->oem[1] = in_page(g_oem, u->up);
#endif
    }
    if (i < n) p->n = 0;  // (too long for the table: nothing rather than half of it)
    p->parent = p->n;
    while (p->parent && p->u[p->parent - 1].lo != '/') p->parent--;
}

static int hex(const char *s, int n) {
    int v = 0;
    for (int i = 0; i < n; i++) {
        char c = s[i];
        int d = is_digit(c) ? c - '0' : c >= 'a' && c <= 'f' ? c - 'a' + 10 : c >= 'A' && c <= 'F' ? c - 'A' + 10 : -1;
        if (d < 0) return -1;
        v = v * 16 + d;
    }
    return v;
}

// The bytes the character u takes at s + i, or 0 if it is another one
static size_t match_unit(const RedactUnit *u, const char *s, size_t i, size_t n) {
    if (i >= n) return 0;
    if (u->lo == '/' && u->up == '/') {
        size_t e = i;
        while (e < n && is_sep(s[e])) e++;
        return e - i;
    }
    unsigned char b = (unsigned char)s[i];
    if (u->lo < 0x80 && u->up < 0x80) return b == u->lo || b == u->up ? 1 : 0;
    uint32_t c;
    size_t len = decode(s + i, n - i, &c);
    if (c == u->lo || c == u->up) return len;
    for (int k = 0; k < 4; k++) {  // (in a code page)
        uint16_t w = k < 2 ? u->ansi[k] : u->oem[k - 2];
        if (!w) continue;
        if (w < 0x100 && b == w) return 1;
        if (w >= 0x100 && i + 1 < n && b == w >> 8 && (unsigned char)s[i + 1] == (w & 0xFF)) return 2;
    }
    // escaped, as Python and JSON write it: \xe9, \u65e5 (its backslash may have gone with the separator before)
    size_t e = i;
    while (e < n && e < i + 2 && s[e] == '\\') e++;
    if ((e > i || (i && s[i - 1] == '\\')) && e < n && (s[e] == 'x' || s[e] == 'u')) {
        int digits = s[e] == 'x' ? 2 : 4;
        if (e + 1 + (size_t)digits <= n) {
            int v = hex(s + e + 1, digits);
            if (v >= 0 && ((uint32_t)v == u->lo || (uint32_t)v == u->up)) return e + 1 + (size_t)digits - i;
        }
    }
    return 0;
}

// The first count units of p, at s + i
static size_t match(const RedactPattern *p, int count, const char *s, size_t i, size_t n) {
    size_t at = i;
    for (int k = 0; k < count; k++) {
        size_t len = match_unit(&p->u[k], s, at, n);
        if (!len) return 0;
        at += len;
    }
    return at - i;
}

// Does what was matched end here, or does a longer name go on ("jo" in "jo.smith" or "john")?
static bool ends_at(const char *s, size_t e, size_t n) {
    if (e >= n) return true;
    bool dot = s[e] == '.';
    if (dot && ++e >= n) return true;
    uint32_t c;
    decode(s + e, n - e, &c);
    if (c < 0x80) return !(is_alpha((char)c) || is_digit((char)c) || c == '_' || (!dot && (c == '-' || c == '~')));
    // (punctuation outside ASCII, such as the quotes of a translated message)
    return (c >= 0xA0 && c <= 0xBF) || (c >= 0x2000 && c <= 0x206F) || (c >= 0x3000 && c <= 0x303F) ||
           (c >= 0xFF00 && c <= 0xFF0F);
}

// The short (8.3) form Windows makes of a name that is long, has spaces or dots, or is outside ASCII: JOSPRE~1. The
// stem keeps some of the name's characters in order, after its first two (or has them and a hash: JO4F2A~1).
static size_t match_short(const RedactUnit *name, int len, const char *s, size_t i, size_t n) {
    int letters = 0, ascii = 0;
    bool odd = false;
    for (int k = 0; k < len; k++) {
        uint32_t c = name[k].lo;
        if (c == ' ' || c == '.') { odd = true; continue; }
        letters++;
        if (c < 0x80) ascii++;
        else odd = true;
    }
    if (!odd && letters <= 8) return 0;
    size_t at = i;
    uint32_t stem[6];
    int m = 0;
    while (at < n && s[at] != '~') {
        if (m == 6 || is_sep(s[at]) || s[at] == ' ') return 0;
        at += decode(s + at, n - at, &stem[m++]);
    }
    if (at + 1 >= n || s[at] != '~' || !is_digit(s[at + 1])) return 0;
    for (at++; at < n && is_digit(s[at]); at++) {}
    if (m < 2 || !ends_at(s, at, n)) return 0;
    int k = 0, hits = 0;
    for (; hits < m && k < len; k++) {
        if (name[k].lo == ' ' || name[k].lo == '.') continue;
        uint32_t c = stem[hits];
        if (c == name[k].lo || c == name[k].up || fold(c, false) == name[k].lo || (c == '_' && name[k].lo >= 0x80)) hits++;
        else if (hits < 2) return 0;  // (the first two are the name's first two)
    }
    if (hits == m) return m >= (ascii < 6 ? (ascii < 2 ? 2 : ascii) : 6) ? at - i : 0;
    bool hash = hits >= 2 && m == 6;
    for (int j = 2; hash && j < 6; j++) hash = stem[j] < 0x80 && (is_digit((char)stem[j]) || ((stem[j] | 32) >= 'a' && (stem[j] | 32) <= 'f'));
    return hash ? at - i : 0;
}

// Does a path start at i? Without one before it on the line, "a/b" or "and/or" is not a path.
static bool anchor_at(const char *s, size_t i, size_t n) {
    if (is_alpha(s[i])) return i + 2 < n && s[i + 1] == ':' && is_sep(s[i + 2]);
    if (!is_sep(s[i])) return false;
    return (i + 1 < n && is_sep(s[i + 1])) || !i || strchr(" \t\"'=(:[<,|", s[i - 1]) != NULL;
}

typedef void (*RedactEmit)(void *ctx, const char *s, size_t n);

static void redact(const char *s, size_t n, RedactEmit emit, void *ctx) {
    size_t done = 0, i = 0;
    bool path = false;  // (a path has started on this line)
    while (i < n) {
        if (s[i] == '\n') { path = false; i++; continue; }
        if (!path && anchor_at(s, i, n)) path = true;
        const char *mark = NULL;
        size_t len = 0;
        // the home folder, not as the end of a longer word, nor the part after a drive ("Z:\\home\\jo"), nor taking
        // the slashes of "file:///home/jo" with it
        if (g_starts[(unsigned char)s[i]] && (!i || !(is_alpha(s[i - 1]) || is_digit(s[i - 1]) || s[i - 1] == '_' || s[i - 1] == '-' || s[i - 1] == '.')) &&
            !(is_sep(s[i]) && ((i + 1 < n && is_sep(s[i + 1]) && g_home_mark[0] == '~') ||
                               (i >= 2 && s[i - 1] == ':' && is_alpha(s[i - 2]) && (i == 2 || !is_alpha(s[i - 3])))))) {
            for (int k = 0; k < g_nhomes; k++) {
                const RedactPattern *h = &g_homes[k];
                size_t m = match(h, h->n, s, i, n);
                if (m > len && ends_at(s, i + m, n)) len = m, mark = g_home_mark;
                if (m || h->parent >= h->n) continue;
                m = match(h, h->parent, s, i, n);  // (its last component in the short form)
                size_t e = m ? match_short(h->u + h->parent, h->n - h->parent, s, i + m, n) : 0;
                if (e && m + e > len) len = m + e, mark = g_home_mark;
            }
        }
        // the account name as a whole component of a path
        if (!mark && path && i && is_sep(s[i - 1]) && !is_sep(s[i])) {
            for (int k = 0; k < g_nnames; k++) {
                size_t m = match(&g_names[k], g_names[k].n, s, i, n);
                if (m > len && ends_at(s, i + m, n)) len = m, mark = g_name_mark;
                if (!m && (m = match_short(g_names[k].u, g_names[k].n, s, i, n)) > len) len = m, mark = g_name_mark;
            }
        }
        if (!mark) { i++; continue; }
        if (i > done) emit(ctx, s + done, i - done);
        emit(ctx, mark, strlen(mark));
        i += len;
        done = i;
        path = true;
    }
    if (n > done) emit(ctx, s + done, n - done);
}

// ---- what to hide
// (the names no account is redacted by: they would take out what every path has)
static bool common_folder(const char *s) {
    static const char *const no[] = {"", "users", "home", "var", "run", "media", "mnt", "tmp", "windows", "program files"};
    for (size_t i = 0; i < sizeof no / sizeof *no; i++) {
        const char *a = s, *b = no[i];
        while (*a && *b && (*a | 32) == *b) a++, b++;
        if (!*a && !*b) return true;
    }
    return false;
}

static void add(RedactPattern *list, int *count, const char *s) {
    if (*count >= MAX_PATTERNS) return;
    RedactPattern *p = &list[*count];
    compile(p, s);
    if (!p->n) return;
    for (int k = 0; k < *count; k++)
        if (list[k].n == p->n && !memcmp(list[k].u, p->u, (size_t)p->n * sizeof *p->u)) return;
    ++*count;
}

static void add_name(const char *name) {
    if (!name || common_folder(name)) return;
    add(g_names, &g_nnames, name);
}

// A home folder, and its last component as a name of the account
static void add_home(const char *home) {
    if (!home) return;
    if (!strncmp(home, "\\\\?\\", 4) && home[4] && home[5] == ':') home += 4;  // (\\?\C:\...: the path inside)
    char h[1024];
    size_t n = strlen(home);
    if (!n || n >= sizeof h) return;
    memcpy(h, home, n + 1);
    while (n && is_sep(h[n - 1])) h[--n] = 0;
    // not a root ("/", "C:") nor /tmp, which some sandboxes set as HOME
    const char *rest = h[0] && h[1] == ':' ? h + 2 : h;
    while (is_sep(*rest)) rest++;
    if (!*rest || !strcmp(h, "/tmp") || n < 3) return;
    add(g_homes, &g_nhomes, h);
    for (int k = 0; k < g_nhomes; k++) {
        const RedactUnit *u = &g_homes[k].u[0];
        if (u->lo == '/') g_starts['/'] = g_starts['\\'] = true;
        else if (u->lo < 0x80) g_starts[u->lo] = g_starts[u->up & 0xFF] = true;
        else memset(g_starts + 0x80, true, 0x80);
    }
    size_t cut = n;
    while (cut && !is_sep(h[cut - 1])) cut--;
    add_name(h + cut);
}

static void reset(int posix) {
    g_nhomes = g_nnames = 0;
    memset(g_starts, 0, sizeof g_starts);
    g_home_mark = posix ? "~" : "%USERPROFILE%";
    g_name_mark = posix ? "$USER" : "%USERNAME%";
#ifdef _WIN32
    DWORD page = 0;
    if (GetLocaleInfoW(LOCALE_SYSTEM_DEFAULT, LOCALE_IDEFAULTANSICODEPAGE | LOCALE_RETURN_NUMBER, (wchar_t *)&page, 2))
        g_ansi = page;
    if (GetLocaleInfoW(LOCALE_SYSTEM_DEFAULT, LOCALE_IDEFAULTCODEPAGE | LOCALE_RETURN_NUMBER, (wchar_t *)&page, 2))
        g_oem = page;
#endif
}

static void done(void) { __atomic_store_n(&g_ready, 1, __ATOMIC_RELEASE); }

void rt_redact_setup(const char *const *homes, const char *const *names, int posix) {
    reset(posix);
    for (int i = 0; homes && homes[i]; i++) add_home(homes[i]);
    for (int i = 0; names && names[i]; i++) add_name(names[i]);
    done();
}

#ifdef _WIN32
static const char *utf8(const wchar_t *w, char *out, int cap) {
    if (!WideCharToMultiByte(CP_UTF8, 0, w, -1, out, cap, NULL, NULL)) out[0] = 0;
    return out;
}

static void add_windows_home(const wchar_t *w) {
    static wchar_t other[600];
    static char a[1800];
    if (!w[0]) return;
    add_home(utf8(w, a, sizeof a));
    DWORD n = GetShortPathNameW(w, other, 600);  // (C:\Users\JOSPRE~1, when the drive keeps short names)
    if (n && n < 600) add_home(utf8(other, a, sizeof a));
    // where it really is (a profile moved behind a junction)
    HANDLE h = CreateFileW(w, 0, FILE_SHARE_READ | FILE_SHARE_WRITE | FILE_SHARE_DELETE, NULL, OPEN_EXISTING,
                           FILE_FLAG_BACKUP_SEMANTICS, NULL);
    if (h == INVALID_HANDLE_VALUE) return;
    n = GetFinalPathNameByHandleW(h, other, 600, FILE_NAME_NORMALIZED | VOLUME_NAME_DOS);
    if (n && n < 600 && !wcsncmp(other, L"\\\\?\\", 4) && wcsncmp(other, L"\\\\?\\UNC\\", 8))
        add_home(utf8(other + 4, a, sizeof a));
    CloseHandle(h);
}

static void read_names(void) {
    static wchar_t w[600], drive[16];
    static char a[1800];
    reset(0);
    DWORD n = GetEnvironmentVariableW(L"USERPROFILE", w, 600);
    if (n && n < 600) add_windows_home(w);
    if (SHGetFolderPathW(NULL, CSIDL_PROFILE, NULL, SHGFP_TYPE_CURRENT, w) == S_OK) add_windows_home(w);
    n = GetEnvironmentVariableW(L"HOMEDRIVE", drive, 16);
    DWORD m = n && n < 16 ? GetEnvironmentVariableW(L"HOMEPATH", w, 580) : 0;
    if (m && m < 580) {
        memmove(w + n, w, (m + 1) * sizeof *w);
        memcpy(w, drive, n * sizeof *w);
        add_windows_home(w);
    }
    n = GetEnvironmentVariableW(L"USERNAME", w, 600);
    if (n && n < 600) add_name(utf8(w, a, sizeof a));
    n = 600;
    if (GetUserNameW(w, &n)) add_name(utf8(w, a, sizeof a));
    done();
}

static INIT_ONCE g_once = INIT_ONCE_STATIC_INIT;
static BOOL CALLBACK once(PINIT_ONCE o, PVOID p, PVOID *c) {
    (void)o, (void)p, (void)c;
    read_names();
    return TRUE;
}
void rt_redact_init(void) { InitOnceExecuteOnce(&g_once, once, NULL, NULL); }
#else
static void read_names(void) {
    reset(1);
    const char *home = getenv("HOME");
    struct passwd *pw = getpwuid(getuid());
    add_home(home);
    if (pw) add_home(pw->pw_dir);
    static char real[4096];
    if (home && realpath(home, real)) add_home(real);
    const char *names[] = {getenv("USER"), getenv("LOGNAME"), pw ? pw->pw_name : NULL};
    for (int i = 0; i < 3; i++) {
        if (!names[i] || !names[i][0] || common_folder(names[i])) continue;
        add_name(names[i]);
        // (the usual places of a home, whatever HOME says: /var/home on Fedora's atomic desktops, /Users on macOS)
        static const char *const under[] = {"/home/", "/var/home/", "/Users/"};
        for (int k = 0; k < 3; k++) {
            char p[512];
            if (snprintf(p, sizeof p, "%s%s", under[k], names[i]) < (int)sizeof p) add_home(p);
        }
    }
    done();
}

static pthread_once_t g_once = PTHREAD_ONCE_INIT;
void rt_redact_init(void) { pthread_once(&g_once, read_names); }
#endif

// ---- writing
// rt_redact_setup from a test stands for this PC's names
static void ready(void) {
    if (!__atomic_load_n(&g_ready, __ATOMIC_ACQUIRE)) rt_redact_init();
}

static bool may_hold_path(const char *s, size_t n) { return memchr(s, '/', n) || memchr(s, '\\', n); }

typedef struct { FILE *f; size_t len; char b[4096]; } RedactOut;
static void out_flush(RedactOut *o) {
    if (o->len) fwrite(o->b, 1, o->len, o->f);
    o->len = 0;
}
static void out_emit(void *ctx, const char *s, size_t n) {
    RedactOut *o = (RedactOut *)ctx;
    if (n > sizeof o->b - o->len) out_flush(o);
    if (n >= sizeof o->b) { fwrite(s, 1, n, o->f); return; }
    memcpy(o->b + o->len, s, n);
    o->len += n;
}

static void write_redacted(FILE *f, const char *s, size_t n) {
    if (!may_hold_path(s, n)) { fwrite(s, 1, n, f); return; }
    ready();
    RedactOut o;
    o.f = f, o.len = 0;
    redact(s, n, out_emit, &o);
    out_flush(&o);
}

static void vwrite(FILE *f, const char *fmt, va_list ap) {
    char b[2048];
    va_list again;
    va_copy(again, ap);
    int n = vsnprintf(b, sizeof b, fmt, ap);
    if (n >= 0 && (size_t)n < sizeof b) write_redacted(f, b, (size_t)n);
    else if (n >= 0) {
        char *big = (char *)malloc((size_t)n + 1);
        if (big) {
            vsnprintf(big, (size_t)n + 1, fmt, again);
            write_redacted(f, big, (size_t)n);
            free(big);
        } else {
            fputs("[log] a line was too long to write\n", f);  // (never unredacted, never half a path)
        }
    }
    va_end(again);
}

void rt_vlogf(const char *fmt, va_list ap) { vwrite(stderr, fmt, ap); }

void rt_logf(const char *fmt, ...) {
    va_list ap;
    va_start(ap, fmt);
    vwrite(stderr, fmt, ap);
    va_end(ap);
}

void rt_outf(const char *fmt, ...) {
    va_list ap;
    va_start(ap, fmt);
    vwrite(stdout, fmt, ap);
    va_end(ap);
}

typedef struct { char *out; size_t cap, len; } RedactStr;
static void str_emit(void *ctx, const char *s, size_t n) {
    RedactStr *d = (RedactStr *)ctx;
    if (n > d->cap - 1 - d->len) n = d->cap - 1 - d->len;
    memcpy(d->out + d->len, s, n);
    d->len += n;
}

size_t rt_redact_str(char *out, size_t cap, const char *in) {
    if (!cap) return 0;
    RedactStr d = {out, cap, 0};
    size_t n = strlen(in);
    if (may_hold_path(in, n)) {
        ready();
        redact(in, n, str_emit, &d);
    } else {
        str_emit(&d, in, n);
    }
    out[d.len] = 0;
    return d.len;
}

typedef struct { char *b; size_t len, cap; bool failed, changed; const char *next; } RedactMem;
static void mem_emit(void *ctx, const char *s, size_t n) {
    RedactMem *m = (RedactMem *)ctx;
    if (s != m->next) m->changed = true;  // (a mark, not the next piece of the input)
    else m->next += n;
    if (m->failed) return;
    if (m->len + n > m->cap) {
        size_t cap = (m->len + n) * 2;
        char *b = (char *)realloc(m->b, cap);
        if (!b) { m->failed = true; return; }
        m->b = b, m->cap = cap;
    }
    memcpy(m->b + m->len, s, n);
    m->len += n;
}

static FILE *open_utf8(const char *path, const char *mode) {
#ifdef _WIN32
    wchar_t w[1300], m[8];
    if (!MultiByteToWideChar(CP_UTF8, 0, path, -1, w, 1300) || !MultiByteToWideChar(CP_UTF8, 0, mode, -1, m, 8)) return NULL;
    return _wfopen(w, m);
#else
    return fopen(path, mode);
#endif
}

void rt_redact_file(const char *path) {
    FILE *f = open_utf8(path, "rb");
    if (!f) return;
    char *in = NULL;
    size_t len = 0, cap = 0, got = 0;
    do {
        if (cap - len < 65536) {
            cap = cap * 2 + 65536;
            char *bigger = (char *)realloc(in, cap);
            if (!bigger) { free(in); fclose(f); return; }
            in = bigger;
        }
        got = fread(in + len, 1, cap - len, f);
        len += got;
    } while (got);
    fclose(f);
    if (len && may_hold_path(in, len)) {
        ready();
        RedactMem m = {NULL, 0, 0, false, false, in};
        redact(in, len, mem_emit, &m);
        if (m.changed && !m.failed && (f = open_utf8(path, "wb"))) {
            fwrite(m.b, 1, m.len, f);
            fclose(f);
        }
        free(m.b);
    }
    free(in);
}
