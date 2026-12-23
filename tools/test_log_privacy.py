"""No log carries the player's account name (runtime/log_redact.c): what a player attaches to a report is public.

1. Every shape the home folder can arrive in, through the filter, against what has to come out.
2. The sources: nothing writes a string to a log without going through it.

usage: python tools/test_log_privacy.py [--speed]     (--speed: also what a line costs)
"""
import os
from pathlib import Path
import re
import shlex
import shutil
import subprocess
import sys
import tempfile

ROOT = Path(__file__).resolve().parent.parent
WINDOWS = os.name == 'nt'
MSYS = Path('C:/msys64/ucrt64/bin')  # (the Windows toolchain, when clang is not on the PATH)
failures = []


def check(what, got, want):
    if got != want:
        failures.append(f'{what}\n      got:  {got!r}\n      want: {want!r}')


# ------------------------------------------------------------------ the sources
# Writes that go to a log or to the console (which RecompLauncher keeps) without the filter.
STRING = re.compile(r'%[-+ #0-9.*]*(?:l|h)?s|APP_DIR|\bDEST\b')
PRINT = re.compile(r'\b(fprintf|fwprintf)\s*\(\s*(stderr|stdout)\s*,|\b(printf|wprintf)\s*\(')
OTHER = re.compile(r'\b(puts|vprintf|perror)\s*\(|\b(fputs|fputws|fwrite|vfprintf)\s*\([^;]*\b(stderr|stdout)\b|'
                   r'\bSDL_Log\w*\s*\(|\bNSLog\s*\(|\bOutputDebugString\w*\s*\(|\bdprintf\s*\(|'
                   r'\bstd::(cerr|cout|clog)\b|\bllvm::(errs|outs)\s*\(|'
                   r'\bwrite\s*\(\s*([12]|STD(ERR|OUT)_FILENO)\s*,')
# (file, what the line has): why it cannot carry the player's folder
ALLOWED = {
    ('runtime/platform/windows.c', 'fputs(g_log_tag, stderr)'): 'the log file\'s own name, without its folder',
    ('runtime/main.c', 'perror("re-exec")'): 'a system error text',
    ('runtime/nvn/maxwell/translate.c', 'program in %s'): 'build/bindless_<n>.bin, relative (a developer\'s switch)',
}
# What each direct WriteFile writes: a log only takes what has been through the filter
WRITEFILE = {
    'tools/installer/installer.c': ['g_log, out', 'h, out', 'f, p, want', 'h, v', 'f, buf'],
    'tools/installer/game_builder.cpp': ['h, data.data()', 'h, out'],
    'runtime/platform/windows.c': ['marker, g_log_tag', 'h, (const char *)buf + done'],
}
DEV_ONLY = {'tools/installer/test_builder.c', 'tools/installer/with_cfg.c'}  # (test programs, not shipped)


def arguments(s, start):
    """the text inside the call's parentheses, from just after '('"""
    depth, i, quote = 1, start, None
    while depth and i < len(s):
        c = s[i]
        if quote:
            if c == '\\':
                i += 1
            elif c == quote:
                quote = None
        elif c in '"\'':
            quote = c
        elif c == '(':
            depth += 1
        elif c == ')':
            depth -= 1
        i += 1
    return s[start:i - 1]


def scan():
    files = [p for p in (ROOT / 'runtime').rglob('*') if p.suffix in ('.c', '.cpp', '.h', '.m', '.mm')]
    files += [p for p in (ROOT / 'tools/installer').glob('*') if p.suffix in ('.c', '.cpp', '.h')]
    bad = []
    for p in sorted(files):
        name = p.relative_to(ROOT).as_posix()
        if name.startswith('runtime/log_redact.') or name in DEV_ONLY:
            continue
        s = p.read_text(encoding='utf-8', errors='replace')
        lines = s.split('\n')

        def report(at, why):
            n = s.count('\n', 0, at)
            line = lines[n]
            if not any(f == name and part in line for f, part in ALLOWED):
                bad.append(f'{name}:{n + 1}: {why}: {line.strip()[:110]}')

        def commented(at):
            head = s[s.rfind('\n', 0, at) + 1:at]
            return '//' in head

        for m in PRINT.finditer(s):
            if commented(m.start()):
                continue
            body = arguments(s, s.index('(', m.start()) + 1)
            fmt = re.sub(r'^\s*(stderr|stdout)\s*,', '', body)
            literal = re.match(r'(?:\s*(?:L?"(?:[^"\\]|\\.)*"|[A-Z_]+))+', fmt)
            if not literal or STRING.search(literal.group(0)):
                report(m.start(), 'writes a string without rt_logf / rt_outf')
        for m in OTHER.finditer(s):
            if not commented(m.start()):
                report(m.start(), 'writes to the log around the filter')
        for m in re.finditer(r'\bWriteFile\s*\(', s):
            body = arguments(s, m.end())
            if not commented(m.start()) and not any(body.startswith(a) for a in WRITEFILE.get(name, [])):
                report(m.start(), 'WriteFile that this test does not know (a log takes redacted text only)')
        # a log a child process writes itself is redacted once it has ended (.json: data the program reads and removes)
        for m in re.finditer(r'\bplat_spawn(?:_no_cfg)?\s*\(\s*(?!const char \*const)', s):
            body = arguments(s, s.index('(', m.start()) + 1)
            if name.startswith('runtime/platform') or commented(m.start()) or re.search(r'\bout\.c_str\(\)', body):
                continue
            if 'rt_redact_file' not in s:
                report(m.start(), 'a child\'s log that nobody redacts')
        for m in re.finditer(r'\bwrite_file\s*\([^;]*L"\.log"|\bwrite_file\s*\([^;]*\\\\[\w.]+\.log"', s):
            if 'redacted(' not in m.group(0) and 'redacted(' not in s[m.start():s.index(';', m.start())]:
                report(m.start(), 'a .log file written without redacted()')
    # the places that hand a whole log to the filter
    for name, needs in {
        'runtime/rt.h': ['#define LOG(...) rt_logf(__VA_ARGS__)'],
        'runtime/platform/windows.c': ['rt_redact_init();'],
        'runtime/platform/linux.c': ['rt_redact_init();'],
        'runtime/platform/macos.c': ['rt_redact_init();'],
        'runtime/gamebuild.c': ['rt_redact_file(path)', 'redact_logs();'],
        'runtime/ui/rando_tab.mm': ['rt_redact_file('],
        'runtime/ui/update_notice.mm': ['rt_redact_file(log.c_str())'],
        'tools/installer/installer.c': ['rt_redact_str(out, sizeof out - 1, line)', 'rt_redact_file(u8(p))'],
        'tools/installer/game_builder.cpp': ['redact_logs(work)', 'redacted(diag)', 'rt_redact_file(u8(p).c_str())',
                                             'rt_redact_str(out, sizeof out - 1, b)'],
        'tools/installer/licenses.sh': ['runtime/log_redact.c'],
    }.items():
        s = (ROOT / name).read_text(encoding='utf-8', errors='replace')
        bad += [f'{name}: without `{n}`' for n in needs if n not in s]
    return bad


# ------------------------------------------------------------------ the filter
DRIVER = r'''
// usage: driver <config> <input> <output>     config: "win" | "posix" | "real", then "home <dir>" / "name <n>" lines.
// input: one line each, written redacted to output. Extra modes: driver file <config> <path>, driver log <config>
#include <pthread.h>
#include <stdint.h>
#include <stdio.h>
#include <stdlib.h>
#include <string.h>
#include <time.h>
#include "log_redact.h"

static char *homes[16], *names[16];
static void setup(const char *path) {
    FILE *f = fopen(path, "rb");
    if (!f) exit(2);
    char line[2048];
    int posix = 0, real = 0, h = 0, n = 0;
    while (fgets(line, sizeof line, f)) {
        line[strcspn(line, "\n")] = 0;
        if (!strcmp(line, "posix")) posix = 1;
        else if (!strcmp(line, "real")) real = 1;
        else if (!strncmp(line, "home ", 5)) homes[h++] = strdup(line + 5);
        else if (!strncmp(line, "name ", 5)) names[n++] = strdup(line + 5);
    }
    fclose(f);
    if (real) rt_redact_init();
    else rt_redact_setup((const char *const *)homes, (const char *const *)names, posix);
}

static const char *g_line;
static void *many(void *arg) {
    for (int i = 0; i < 500; i++) rt_logf("[t%d] %s #%d\n", (int)(intptr_t)arg, g_line, i);
    return NULL;
}

int main(int argc, char **argv) {
    if (argc < 3) return 2;
    if (!strcmp(argv[1], "file")) {
        setup(argv[2]);
        rt_redact_file(argv[3]);
        return 0;
    }
    if (!strcmp(argv[1], "threads")) {  // threads <config> <input>: four threads log the input's first line (stderr)
        setup(argv[2]);
        static char line[1024];
        FILE *f = fopen(argv[3], "rb");
        if (!f || !fgets(line, sizeof line, f)) return 2;
        fclose(f);
        line[strcspn(line, "\n")] = 0;
        g_line = line;
        setvbuf(stderr, NULL, _IONBF, 0);
        pthread_t t[4];
        for (int i = 0; i < 4; i++) pthread_create(&t[i], NULL, many, (void *)(intptr_t)i);
        for (int i = 0; i < 4; i++) pthread_join(t[i], NULL);
        return 0;
    }
    if (!strcmp(argv[1], "long")) {  // long <config> <input>: the input's first line 200 times over in one call
        setup(argv[2]);
        static char line[1024], big[220000];
        FILE *f = fopen(argv[3], "rb");
        if (!f || !fgets(line, sizeof line, f)) return 2;
        fclose(f);
        line[strcspn(line, "\n")] = 0;
        for (int i = 0; i < 200; i++) strcat(strcat(big, line), ";");
        rt_logf("%s\n", big);
        rt_outf("%s\n", big);
        return 0;
    }
    if (!strcmp(argv[1], "speed")) {  // speed <config> <input>: ns a line, plain fwrite against rt_logf, to the null device
        setup(argv[2]);
        static char lines[8][1024];
        FILE *f = fopen(argv[3], "rb");
        int n = 0;
        while (f && n < 8 && fgets(lines[n], sizeof lines[n], f)) n++;
        if (f) fclose(f);
#ifdef _WIN32
        if (!freopen("NUL", "wb", stderr)) return 2;
#else
        if (!freopen("/dev/null", "wb", stderr)) return 2;
#endif
        setvbuf(stderr, NULL, _IONBF, 0);
        for (int k = 0; k < n; k++) {
            double ns[2] = {1e12, 1e12};
            for (int round = 0; round < 10; round++) {  // (the best of five each: the machine does other things)
                int way = round & 1;
                struct timespec a, b;
                clock_gettime(CLOCK_MONOTONIC, &a);
                for (int i = 0; i < 20000; i++) {
                    if (way) {
                        rt_logf("%s", lines[k]);
                    } else {
                        char s[2048];
                        int len = snprintf(s, sizeof s, "%s", lines[k]);
                        fwrite(s, 1, (size_t)len, stderr);
                    }
                }
                clock_gettime(CLOCK_MONOTONIC, &b);
                double t = ((b.tv_sec - a.tv_sec) * 1e9 + (b.tv_nsec - a.tv_nsec)) / 20000;
                if (t < ns[way]) ns[way] = t;
            }
            printf("%3d bytes: %.0f ns a line, %.0f through the filter\n", (int)strlen(lines[k]), ns[0], ns[1]);
        }
        return 0;
    }
    setup(argv[1]);
    FILE *in = fopen(argv[2], "rb"), *out = fopen(argv[3], "wb");
    if (!in || !out) return 2;
    static char line[8192], r[32768];
    while (fgets(line, sizeof line, in)) {
        line[strcspn(line, "\n")] = 0;
        rt_redact_str(r, sizeof r, line);
        fprintf(out, "%s\n", r);
    }
    char tiny[12];  // (a cut output stays inside its buffer)
    size_t len = rt_redact_str(tiny, sizeof tiny, "C:\\Users\\nobody\\a long tail");
    if (len >= sizeof tiny || strlen(tiny) != len) return 3;
    fclose(in);
    fclose(out);
    return 0;
}
'''


def code_pages():
    """the system's ANSI and OEM code pages, as Python codec names (what a program that is not UTF-8 writes)"""
    if not WINDOWS:
        return []
    import ctypes
    found = []
    for kind in (0x1004, 0x000B):  # LOCALE_IDEFAULTANSICODEPAGE, LOCALE_IDEFAULTCODEPAGE
        value = ctypes.c_uint32()
        if ctypes.windll.kernel32.GetLocaleInfoW(0x0800, kind | 0x20000000, ctypes.byref(value), 2):
            if value.value and value.value != 65001:
                found.append(f'cp{value.value}')
    return found


def table(tmp):
    """(config lines, [(input, expected)]) for each account"""
    P, N = '%USERPROFILE%', '%USERNAME%'
    same = lambda s: (s, s)
    jose = 'José Prueba'
    home = f'C:\\Users\\{jose}'
    accented = [
        (f'[paths] data: {home}\\Games\\SMRPG', f'[paths] data: {P}\\Games\\SMRPG'),
        (f'[paths] data: C:/Users/{jose}/Games/SMRPG', f'[paths] data: {P}/Games/SMRPG'),
        (f'C:\\Users/{jose}\\a/b', f'{P}\\a/b'),
        (f'c:\\users\\josé prueba\\x', f'{P}\\x'),
        (f'C:\\USERS\\JOSÉ PRUEBA\\X', f'{P}\\X'),
        (f'{home}', P),
        (f'{home}\\', f'{P}\\'),
        (f"can't open '{home}' (error 5)", f"can't open '{P}' (error 5)"),
        (f'"{home}\\a b\\c.sav": no such file', f'"{P}\\a b\\c.sav": no such file'),
        (f'({home}) {home}, {home}: {home}; [{home}] <{home}> {home}.', f'({P}) {P}, {P}: {P}; [{P}] <{P}> {P}.'),
        (f'«{home}» “{home}”', f'«{P}» “{P}”'),
        (f'from {home}\\a to D:\\Games and {home}\\b', f'from {P}\\a to D:\\Games and {P}\\b'),
        (f'\\\\?\\{home}\\very\\long', f'\\\\?\\{P}\\very\\long'),
        (f'C:\\\\Users\\\\{jose}\\\\x', f'{P}\\\\x'),
        # the short (8.3) forms
        ('C:\\Users\\JOSPRE~1\\AppData\\Local\\overlay.dll', f'{P}\\AppData\\Local\\overlay.dll'),
        ('C:\\Users\\JOSÉPR~1\\x', f'{P}\\x'),
        ('c:/users/jospre~2/x', f'{P}/x'),
        # moved to another drive, or under another folder: the account name as a folder
        (f'E:\\Users\\{jose}\\Games', f'E:\\Users\\{N}\\Games'),
        (f'D:\\{jose}', f'D:\\{N}'),
        ('D:\\Old\\JOSPRE~1\\x', f'D:\\Old\\{N}\\x'),
        (f'\\\\NAS\\homes\\{jose}\\saves', f'\\\\NAS\\homes\\{N}\\saves'),
        (f'/c/Users/{jose}/x', f'/c/Users/{N}/x'),
        # as Python and JSON escape it
        ('File "C:\\\\Users\\\\Jos\\xe9 Prueba\\\\gen.py"', f'File "{P}\\\\gen.py"'),
        ('"C:\\\\Users\\\\Jos\\u00e9 Prueba\\\\x"', f'"{P}\\\\x"'),
        ('C:\\Users\\Jos\\xc9 Prueba\\x', f'{P}\\x'),
        # not this account's
        same(f'C:\\Users\\{jose}s\\x'),
        same(f'C:\\Users\\{jose}-old\\x'),
        same('C:\\Users\\Public\\x'),
        same(f'the player is {jose}'),
        same(''),
        same('[info] nothing to hide here: 60/60 fps, CPU/GPU, N/A'),
        ((f'D:\\x{"y" * 6000}\\{jose}\\z {home}'), f'D:\\x{"y" * 6000}\\{N}\\z {P}'),
    ]
    japanese = '山田 太郎'
    kanji = [
        (f'C:\\Users\\{japanese}\\ゲーム', f'{P}\\ゲーム'),
        (f'c:/users/{japanese}/x', f'{P}/x'),
        (f'E:\\{japanese}\\x', f'E:\\{N}\\x'),
        (f'C:\\Users\\\\u5c71\\u7530 \\u592a\\u90ce\\x', f'{P}\\x'),
        same(f'C:\\Users\\{japanese}郎\\x'),
    ]
    short = []
    for n in ('pc', 'user', 'a'):
        short.append(([f'home C:\\Users\\{n}', f'name {n}'], [
            (f'C:\\Users\\{n}\\x', f'{P}\\x'),
            (f'D:\\{n}\\x', f'D:\\{N}\\x'),
            same(f'[pcore] the {n} has a user of a pc: {n}, {n}.'),
            same(f'and/{n} either/or {n}/{n} (no path on this line)'),
            same(f'C:\\Games\\{n}.txt C:\\Games\\my{n}\\x C:\\Games\\{n}name\\x C:\\Games\\{n}_1\\x'),
            same('C:\\Program Files\\Steam\\steamapps\\common'),
        ]))
    other_pages = []
    for page in code_pages():  # bytes of the system's code pages, not UTF-8
        try:
            raw = home.encode(page)
        except UnicodeEncodeError:
            continue
        other_pages.append((raw + b'\\x', P.encode() + b'\\x'))
    posix = [
        ('[paths] data: /home/jose/.local/share/smrpg', '[paths] data: ~/.local/share/smrpg'),
        ('/var/home/jose/Games', '~/Games'),
        ('/home/JOSE/x', '~/x'),
        ('/Users/jose/Library/x', '~/Library/x'),
        ("can't open '/home/jose': denied", "can't open '~': denied"),
        ('file:///home/jose/x', 'file://~/x'),
        ('/run/media/jose/SD CARD/SMRPG', '/run/media/$USER/SD CARD/SMRPG'),
        ('/media/jose/usb', '/media/$USER/usb'),
        ('/run/host/home/jose/x', '/run/host/home/$USER/x'),
        ('Z:\\home\\jose\\x', 'Z:\\home\\$USER\\x'),
        same('/home/josefa/x /home/jose2/x /home/jose.bak/x'),
        same('jose pressed a button'),
        same('/usr/lib/x86_64-linux-gnu/libvulkan.so.1'),
    ]
    spanish_accent = [
        ('/home/josé/x', '~/x'),
        ('/run/media/JOSÉ/sd', '/run/media/$USER/sd'),
    ]
    cases = [([f'home {home}', f'name {jose}'], accented),
             ([f'home C:\\Users\\{japanese}', f'name {japanese}'], kanji),
             (['posix', 'home /home/jose', 'home /var/home/jose', 'home /Users/jose', 'name jose'], posix),
             (['posix', 'home /home/josé', 'name josé'], spanish_accent),
             # the profile itself moved, and given with its trailing slash or with \\?\ in front
             (['home \\\\?\\D:\\Perfiles\\José\\', 'name José'],
              [('D:\\Perfiles\\José\\x', f'{P}\\x'), ('C:\\Users\\José\\x', f'C:\\Users\\{N}\\x')]),
             # no home, a root, or a name that is a folder every path has: nothing is taken out
             (['home ', 'home C:\\', 'name Users'], [same('C:\\Users\\x\\y')]),
             (['posix', 'home /', 'home /tmp', 'name home'], [same('/home/x /tmp/y')])]
    cases += short
    if other_pages:
        cases.append(([f'home {home}', f'name {jose}'], other_pages))
    return cases


def run(exe, *args, **kw):
    return subprocess.run([str(exe), *map(str, args)], check=True, timeout=60, **kw)


def filter_tests(tmp, speed):
    if not (ROOT / 'runtime/log_redact.c').is_file():
        failures.append('runtime/log_redact.c: there is no filter')
        return
    (tmp / 'driver.c').write_text(DRIVER, encoding='utf-8')
    exe = tmp / ('driver.exe' if WINDOWS else 'driver')
    compiler = os.environ.get('CC') or (shutil.which('clang') and 'clang') or (MSYS / 'clang.exe').as_posix()
    if WINDOWS and MSYS.is_dir():  # (also for the runs: the driver needs the toolchain's DLLs)
        os.environ['PATH'] = os.environ.get('PATH', '') + os.pathsep + str(MSYS)
    env = dict(os.environ, TMP=str(tmp), TEMP=str(tmp), TMPDIR=str(tmp))  # (the compiler's temporary files, here)
    subprocess.run(shlex.split(compiler) +
                   ['-std=gnu11', '-O2', '-Wall', '-pthread', '-Iruntime', 'runtime/log_redact.c', str(tmp / 'driver.c'),
                    '-o', str(exe)], cwd=ROOT, check=True, env=env)

    def config(lines):
        c = tmp / 'config'
        c.write_bytes(('\n'.join(lines) + '\n').encode('utf-8'))
        return c

    def filtered(lines, inputs):
        data = b''.join((s if isinstance(s, bytes) else s.encode('utf-8')) + b'\n' for s in inputs)
        (tmp / 'in').write_bytes(data)
        run(exe, config(lines), tmp / 'in', tmp / 'out')
        return (tmp / 'out').read_bytes().split(b'\n')[:-1]

    count = 0
    for lines, cases in table(tmp):
        got = filtered(lines, [c[0] for c in cases])
        check('a line per case', len(got), len(cases))
        for (given, want), out in zip(cases, got):
            if isinstance(want, str):
                out = out.decode('utf-8', errors='replace')
            check(f'{lines[-1]}: {given[:100]!r}', out, want)
            count += 1

    accented = ['home C:\\Users\\José Prueba', 'name José Prueba']
    # a file a child process wrote: rewritten, or left alone; a missing or an empty one is not an error
    log = tmp / 'child é.log'
    log.write_bytes('a\r\nC:\\Users\\José Prueba\\x: error\r\nb/c\r\n/no newline at the end '
                    'C:\\Users\\José Prueba'.encode('utf-8'))
    # (the path goes on the command line: its own name is plain where the driver gets it)
    plain = tmp / 'child.log'
    shutil.copyfile(log, plain)
    run(exe, 'file', config(accented), plain)
    check('a child log', plain.read_bytes(),
          b'a\r\n%USERPROFILE%\\x: error\r\nb/c\r\n/no newline at the end %USERPROFILE%')
    plain.write_bytes(b'nothing/to do here\n')
    os.utime(plain, (1000000, 1000000))
    run(exe, 'file', config(accented), plain)
    check('a log with nothing to hide is not rewritten', int(plain.stat().st_mtime), 1000000)
    plain.write_bytes(b'')
    run(exe, 'file', config(accented), plain)
    check('an empty log', plain.read_bytes(), b'')
    run(exe, 'file', config(accented), tmp / 'there is no such.log')
    check('a missing log stays missing', (tmp / 'there is no such.log').exists(), False)

    # one call longer than any buffer, to the log and to the console; four threads at once
    (tmp / 'in').write_bytes('C:\\Users\\José Prueba\\Games\n'.encode('utf-8'))
    r = run(exe, 'long', config(accented), tmp / 'in', capture_output=True)
    want = b'%USERPROFILE%\\Games;' * 200
    check('a long line to the log', r.stderr.replace(b'\r', b''), want + b'\n')
    check('a long line to the console', r.stdout.replace(b'\r', b''), want + b'\n')
    r = run(exe, 'threads', config(accented), tmp / 'in', capture_output=True)
    got = sorted(r.stderr.replace(b'\r', b'').split(b'\n')[:-1])
    check('four threads at once', got,
          sorted(b'[t%d] %%USERPROFILE%%\\Games #%d' % (t, i) for t in range(4) for i in range(500)))

    # the real start: the names of this run's environment, of the profile folder that exists and of this PC
    fake = tmp / 'José Prueba'
    (fake / 'Games').mkdir(parents=True)
    real_env = dict(os.environ)
    if WINDOWS:
        real_env.update(USERPROFILE=str(fake), USERNAME='José Prueba')
        marks = ('%USERPROFILE%', '\\')
    else:
        real_env.update(HOME=str(fake), USER='José Prueba', LOGNAME='José Prueba')
        marks = ('~', '/')
    inputs = [str(fake / 'Games'), str(fake).replace('\\', '/') + '/Games', str(fake / 'Games').upper()]
    if WINDOWS:
        import ctypes
        buf = ctypes.create_unicode_buffer(1000)
        if ctypes.windll.kernel32.GetShortPathNameW(str(fake / 'Games'), buf, 1000) and '~' in buf.value:
            inputs.append(buf.value)
    mine = str(Path.home())  # (this PC's own profile, which the start also asks the system for)
    inputs.append(str(Path(mine) / 'Games') if not WINDOWS else os.path.join(os.environ.get('USERPROFILE', mine), 'Games'))
    (tmp / 'in').write_bytes(''.join(s + '\n' for s in inputs).encode('utf-8'))
    run(exe, config(['real']), tmp / 'in', tmp / 'out', env=real_env)
    for given, out in zip(inputs, (tmp / 'out').read_text(encoding='utf-8').split('\n')):
        check(f'real start: {given[-60:]!r}', out.startswith(marks[0]) and 'prueba' not in out.lower()
              and out.lower().endswith('games'), True)
        count += 1
    print(f'{count} shapes of the home folder through the filter')

    if speed:
        (tmp / 'in').write_text('[info] frame 1234: 60.0 fps, gpu 4.1 ms, nothing to redact\n'
                                '[gamebuild] 12/340 done in 3s, a/b c/d and e\\f in a line that is not a path\n'
                                '[paths] data: D:\\Games\\SMRPG Recomp\\extracted\\romfs\\Data\\StreamingAssets\n'
                                '[paths] data: C:\\Users\\José Prueba\\AppData\\Local\\Programs\\SMRPG Recomp\n',
                                encoding='utf-8')
        full = accented + ['home C:\\Users\\JOSPRE~1', 'home D:\\Perfiles\\José Prueba']
        run(exe, 'speed', config(full), tmp / 'in')


def main():
    for bad in scan():
        failures.append(bad)
    (ROOT / 'build').mkdir(exist_ok=True)
    with tempfile.TemporaryDirectory(prefix='log-privacy-', dir=ROOT / 'build') as directory:
        filter_tests(Path(directory), '--speed' in sys.argv)
    out = sys.stdout.buffer
    for f in failures[:200]:
        out.write(('FAIL  ' + f + '\n').encode('utf-8'))
    if failures:
        out.write(f'{len(failures)} failures\n'.encode())
        return 1
    print('no log carries the account name: the filter and the sources pass')
    return 0


if __name__ == '__main__':
    sys.exit(main())
