#!/bin/bash
# tools/installer/toolchain.sh <output>: the builder\ folder that goes with the program (`make installer`), with everything
# builder.dll needs to build the game code on the PC of whoever installs it, without anything of this PC:
#   - builder.dll (already in <output>) and its DLLs: libclang-cpp, libLLVM and what they load (from MSYS2 UCRT64);
#   - clang\include: clang's headers (all of them: they are its own, 16 MB);
#   - mingw\include: of MinGW-w64's, only the ones the game code includes (cpu.h and simd.h, which includes simd_fp.h;
#     gamelib_entry.c and game_overrides.c; with the game code's options, for x86-64-v3, -v2 and x86-64): the list comes
#     from clang -MD;
#   - mingw\lib: MinGW-w64's CRT and libgcc, as in `make`'s link line (game_builder.cpp link_lib);
#   - python\: MSYS2's Python 3.14 (GCC: no Microsoft runtime) with capstone, unicorn and lz4, from the packages pinned in
#     python_packages.txt, with only what the generator uses, and the generator (tools/gen.py and its modules and data).
#     builder.dll sets its home and loads it isolated (game_builder.cpp py_load).
# At the end it checks that a test compilation with only these headers goes well.
set -euo pipefail
cd "$(dirname "$0")/../.."
O=$1
U=/ucrt64
CLANG_VER=$(ls $U/lib/clang | sort -V | tail -1)
GCC_DIR=$(ls -d $U/lib/gcc/x86_64-w64-mingw32/* | sort -V | tail -1)
W=build/builder-work
rm -rf "$W" "$O/clang" "$O/mingw" "$O/python"
mkdir -p "$W" "$O/clang" "$O/mingw/include" "$O/mingw/lib" "$O/python"

# 1. the DLLs that builder.dll and libclang-cpp / libLLVM load (MSYS2's; those of an earlier version, out).
#    libffi-8.dll has the same name as Python's: LLVM loads the one here first and _ctypes uses it (Windows reuses the DLL
#    already loaded under that name); it is the same API, and MinGW's libffi takes the FFI_WIN64 convention that MSVC's
#    Python asks for. Python's own copy (python\libffi-8.dll) stays as a fallback.
find "$O" -maxdepth 1 -name '*.dll' ! -name builder.dll -delete
for d in $(ldd "$O/builder.dll" | awk '/ucrt64/ {print $3}' | sort -u); do cp "$d" "$O/"; done

# 2. clang's headers (all of them) and the MinGW-w64 ones the game code uses
cp -R $U/lib/clang/$CLANG_VER/include "$O/clang/include"
printf '#include "cpu.h"\n#include "simd.h"\n' > $W/probe.c  # (simd_fp.h is a template of simd.h: it does not go alone)
for cpu in x86-64-v3 x86-64-v2 x86-64; do
    for src in $W/probe.c tools/gamelib_entry.c tools/game_overrides.c; do
        clang -O1 -fno-strict-aliasing -fvisibility=hidden -D_FILE_OFFSET_BITS=64 -march=$cpu -Iruntime '-DGAMELIB_ID="0"' \
            -c $src -o $W/o.o -MD -MF $W/$cpu-$(basename $src).d
    done
done
n=0
for h in $(cat $W/*.d | tr ' ' '\n' | tr -d '\r\\' | grep -i "msys64/ucrt64/include/" | sed 's|.*/ucrt64/include/||I' | sort -u); do
    mkdir -p "$O/mingw/include/$(dirname "$h")"
    cp "$U/include/$h" "$O/mingw/include/$h"
    n=$((n + 1))
done
echo "builder: $n MinGW-w64 headers"

# 3. MinGW-w64's CRT and libgcc (`make`'s link line: clang -shared -###)
cp $U/lib/dllcrt2.o $GCC_DIR/crtbegin.o $GCC_DIR/crtend.o "$O/mingw/lib/"
for l in mingw32 moldname mingwex msvcrt pthread advapi32 shell32 user32 kernel32; do cp $U/lib/lib$l.a "$O/mingw/lib/"; done
cp $GCC_DIR/libgcc.a "$O/mingw/lib/"
if [ -f $GCC_DIR/libgcc_s.a ]; then cp $GCC_DIR/libgcc_s.a "$O/mingw/lib/"; else cp $U/lib/libgcc_s.a "$O/mingw/lib/"; fi

# 4. the generator's Python (isolated by builder.dll), its packages and the generator: MSYS2's builds, from the packages
#    pinned in tools/installer/python_packages.txt (downloaded once into build/sources/msys2-pkgs), not from what MSYS2
#    has installed. In builder\python: libpython3.14.dll and the DLLs it and the modules load (libgcc_s, winpthreads,
#    libffi, zlib: MSYS2's installed ones, the versions of third_party_sources.txt: licenses.sh checks them); in
#    lib\python3.14 the standard library without what the generator doesn't use, the extension modules it imports (seen
#    with a hook listing each .pyd while it generated main and sdk) and capstone, unicorn (with libunicorn.dll in
#    unicorn\lib, where its binding looks first) and lz4. Its output is the same, byte for byte, as with python.org's 3.12.
PK=build/sources/msys2-pkgs
X=$W/py
mkdir -p "$PK" "$X"
while read -r file sha; do
    case "$file" in ''|'#'*) continue ;; esac
    [ -f "$PK/$file" ] || curl -fsSL -o "$PK/$file" "https://repo.msys2.org/mingw/ucrt64/$file"
    echo "$sha  $PK/$file" | sha256sum -c --quiet || { echo "builder: $file is not the pinned one"; exit 1; }
    tar --zstd -xf "$PK/$file" -C "$X"
done < tools/installer/python_packages.txt
PYV=3.14
XP=$X/ucrt64/lib/python$PYV
L=$O/python/lib/python$PYV
mkdir -p "$L/lib-dynload" "$L/site-packages" "$O/python/gen/tools/rando" "$O/python/gen/runtime/game_addresses"
cp $X/ucrt64/bin/libpython$PYV.dll "$O/python/"
for d in libgcc_s_seh-1 libwinpthread-1 libffi-8 libz-1; do cp $U/bin/$d.dll "$O/python/"; done
(cd "$XP" && tar -cf - --exclude=test --exclude=tests --exclude=idlelib --exclude=tkinter --exclude=turtledemo \
    --exclude=ensurepip --exclude=pydoc_data --exclude=lib2to3 --exclude=__pycache__ --exclude=site-packages \
    --exclude=lib-dynload --exclude='config-*' --exclude=venv --exclude=sqlite3 --exclude=curses --exclude=dbm .) |
    tar -xf - -C "$L"
for m in _bisect _ctypes _json _random _socket _struct binascii math zlib; do
    cp "$XP"/lib-dynload/$m.cp314-*.pyd "$L/lib-dynload/"
done
for pk in capstone unicorn lz4; do cp -R "$XP/site-packages/$pk" "$L/site-packages/"; done
mkdir -p "$L/site-packages/unicorn/lib"
cp $X/ucrt64/bin/libunicorn.dll "$L/site-packages/unicorn/lib/"
find "$O/python" -name '__pycache__' -prune -exec rm -rf {} +
cp tools/gen.py tools/lifter.py tools/analyze.py tools/nso.py tools/passes.py tools/patches.py tools/simd_c.py \
   tools/game_addresses.py "$O/python/gen/tools/"
cp tools/rando/patch_variants.json "$O/python/gen/tools/rando/"
cp runtime/game_addresses/*.h "$O/python/gen/runtime/game_addresses/"

# 5. the check: the game code compiles with only these headers (clang, -nostdinc)
for src in $W/probe.c tools/game_overrides.c; do
    clang -O1 -fno-strict-aliasing -march=x86-64-v3 -nostdinc -isystem "$O/clang/include" -isystem "$O/mingw/include" \
        -Iruntime -c $src -o $W/o2.o || { echo "builder: $src does not compile with the copied headers"; exit 1; }
done
# 6. at the top level, only what is expected (anything else, a forgotten temporary file..., would go into the installer)
extra=$(cd "$O" && ls -A | grep -vxE 'builder\.dll|[A-Za-z0-9_+.-]+\.dll|clang|mingw|python' || true)
[ -z "$extra" ] || { echo "builder: unexpected in $O: $extra"; exit 1; }
echo "builder: $(find "$O" -type f | wc -l) files, $(du -sh "$O" | cut -f1)"
