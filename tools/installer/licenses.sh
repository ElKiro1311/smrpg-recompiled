#!/bin/bash
# tools/installer/licenses.sh <folder that is distributed>: <folder>/licenses with the license texts of everything that goes
# with the program (LICENSES.txt lists them) and the source code of what requires giving it. The generator loads Unicorn
# 2.1.4 (GPL-2.0) into the installer's process, which makes the installer a GPL 2 program: the source code of everything
# that runs in that process goes with it. In licenses/sources: Unicorn's, Capstone's and lz4's (MSYS2's source packages,
# checked by their sha256), the installer's and its builder's (tools/installer) and FFmpeg's (LGPL); the generator's goes as it is in
# builder/python/gen; the rest is attached to the release (third_party_sources.txt, `make release-sources`).
# licenses/SOURCES.txt lists where each one is; this stops if MSYS2's packages or Python are other versions than those of
# third_party_sources.txt. From the Makefile (`make installer`, which passes APP_VER), in MSYS2 UCRT64.
set -euo pipefail
cd "$(dirname "$0")/../.."
D=$1/licenses
mkdir -p "$D/sources"
U=/ucrt64/share/licenses
VENV=build/gen-venv/Lib/site-packages

cp LICENSE "$D/LAS-Recomp-LICENSE.txt"
cp tools/installer/LICENSES.txt "$D/README-LICENSES.txt"
cp third_party/amd-fsr/AMD-FSR-SDK-LICENSE.md "$D/"
# (SMRPG) NVIDIA Streamline's DLLs (DLSS, DLSS Frame Generation, Reflex): Streamline is MIT (with its third-party
# notices); DLSS and DLSS-G (NGX) go under the NVIDIA RTX SDKs license, Reflex under NVIDIA's SDK license
SLSDK=${STREAMLINE:-../sdk-nvidia/sl}  # (as the Makefile)
cp third_party/nvidia-streamline/LICENSE.txt "$D/NVIDIA-Streamline-LICENSE.txt"
if [ "${WITH_STREAMLINE:-0}" = 1 ]; then  # (with NVIDIA's DLLs only: the Makefile's WITH_STREAMLINE=1)
    cp "$SLSDK/3rd-party-licenses.md" "$D/NVIDIA-Streamline-3rd-party-licenses.md"
    cp "$SLSDK/bin/x64/nvngx_dlss.license.txt" "$D/NVIDIA-RTX-SDKs-LICENSE.txt"
    cp "$SLSDK/bin/x64/reflex.license.txt" "$D/NVIDIA-Reflex-SDK-LICENSE.txt"
fi
# (SMRPG) lsfg.dll, Lossless Scaling frame generation (LSFG 3.1): the code of lsfg-vk-android (release branch) with its
# submodules (DXVK's DXBC translator, pe-parse and volk); the player's Lossless.dll NEVER goes with the installer
LSFGV=${LSFG_SRC:-../deps/src/lsfg-vk-android}  # (as tools/lsfg/build.sh)
cp "$LSFGV/LICENSE.md" "$D/lsfg-vk-android-LICENSE.txt"
cp "$LSFGV/thirdparty/dxbc/LICENSE.md" "$D/DXVK-dxbc-LICENSE.md"
cp "$LSFGV/thirdparty/pe-parse/LICENSE" "$D/pe-parse-LICENSE.txt"
cp "$LSFGV/thirdparty/volk/LICENSE.md" "$D/volk-LICENSE.txt"
cp build/deps-win/src/ffmpeg/COPYING.LGPLv2.1 "$D/FFmpeg-LGPLv2.1.txt"
cp build/deps-win/src/ffmpeg-9.0.2.tar.xz "$D/sources/"  # (LGPL: its source goes with the binary; sha256 in build_deps_windows.sh)
cp third_party/ryujinx/LICENSE.txt "$D/Ryujinx-LICENSE.txt"  # (runtime/services/audio.c: the mixer and the reverb, ported)
cp third_party/fonts/Baloo2/OFL.txt "$D/Baloo2-OFL.txt"
cp third_party/fonts/BIZUDPGothic/OFL.txt "$D/BIZUDPGothic-OFL.txt"
cp third_party/fonts/DejaVu/LICENSE "$D/DejaVu-LICENSE.txt"
cp third_party/imgui/LICENSE.txt "$D/DearImGui-LICENSE.txt"
cp third_party/smaa/LICENSE.txt "$D/SMAA-LICENSE.txt"
# the MSYS2 DLLs that go with the program and with the builder (and zstd, inside the installer)
cp $U/SDL3/LICENSE.txt "$D/SDL3-LICENSE.txt"
cp $U/opus/COPYING "$D/Opus-COPYING.txt"
cp $U/shaderc/LICENSE "$D/shaderc-LICENSE.txt"
cp $U/glslang/LICENSE.txt "$D/glslang-LICENSE.txt"
cp $U/spirv-tools/LICENSE "$D/SPIRV-Tools-LICENSE.txt"
cp $U/libiconv/COPYING.LIB "$D/libiconv-COPYING.LIB.txt"
cp $U/winpthreads/COPYING "$D/winpthreads-COPYING.txt"
cp $U/gcc/COPYING.RUNTIME "$D/GCC-COPYING.RUNTIME.txt"
cp $U/gcc/COPYING3 "$D/GCC-COPYING3.txt"
cp $U/crt/COPYING.MinGW-w64-runtime.txt "$D/MinGW-w64-runtime-COPYING.txt"
cp $U/headers/COPYING "$D/MinGW-w64-headers-COPYING.txt"
cp $U/zstd/LICENSE "$D/zstd-LICENSE.txt"
cp $U/vulkan-memory-allocator/LICENSE.txt "$D/VMA-LICENSE.txt"  # (all of it is inside smrpg-recomp.exe: vma.cpp)
cp $U/llvm/LICENSE "$D/LLVM-LICENSE.txt"      # (LLVM, clang and lld: Apache 2.0 with the LLVM exceptions)
cp $U/libffi/LICENSE "$D/libffi-LICENSE.txt"
cp $U/libxml2/COPYING "$D/libxml2-COPYING.txt"
cp $U/zlib/LICENSE "$D/zlib-LICENSE.txt"
# the generator: MSYS2's Python with Capstone, lz4 and Unicorn (all of them in the installer's process), from the packages
# of python_packages.txt (toolchain.sh unpacked them into build/builder-work/py): their license texts; the source packages
# of the three, checked by their sha256 (and against MSYS2's signature when added), go in licenses/sources; Python's is
# attached to the release (third_party_sources.txt)
PYVER=3.14.10
XL=build/builder-work/py/ucrt64/share/licenses
cp $XL/python3.14/LICENSE "$D/Python-LICENSE.txt"
cp $XL/python-capstone/LICENSE.TXT "$D/Capstone-LICENSE.txt"
cp $XL/python-lz4/LICENSE "$D/lz4-LICENSE.txt"
cp $XL/unicorn/COPYING "$D/Unicorn-GPL-2.0.txt"
# (lz4-LICENSE.txt is that of the Python bindings; the LZ4 library in C inside them is BSD-2: its notice, from the bindings'
# source code on PyPI - the same 4.4.5 that MSYS2's source package builds -, checked by its sha256)
L4=build/sources/lz4-4.4.5.tar.gz
L4SHA=5f0b9e53c1e82e88c10d7c180069363980136b9d7a8306c4dca4f760d60c39f0
[ -f $L4 ] || { mkdir -p build/sources; curl -fsSL -o $L4 https://files.pythonhosted.org/packages/source/l/lz4/lz4-4.4.5.tar.gz; }
echo "$L4SHA  $L4" | sha256sum -c --quiet
tar -xzOf $L4 lz4-4.4.5/lz4libs/lz4.h | awk 'NR==1,/\*\//' > "$D/LZ4-library-BSD-2.txt"
while read -r name sha; do
    f=build/sources/third-party/$name
    [ -f $f ] || { mkdir -p build/sources/third-party; curl -fsSL -o $f https://repo.msys2.org/mingw/sources/$name; }
    echo "$sha  $f" | sha256sum -c --quiet || { echo "licenses: $name is not the pinned one"; exit 1; }
    cp $f "$D/sources/"
done <<'LIST'
mingw-w64-unicorn-2.1.4-5.src.tar.zst 6e7073d4b886f7132993055d11fde8d8d1f131cb72191aca7193b2381c840991
mingw-w64-capstone-5.0.9-1.src.tar.zst adbb8f9cfef2b5f5eb65493a9de5eb2be9b6627b36c433ac1f82076357a9e938
mingw-w64-python-lz4-4.4.5-3.src.tar.zst f276f1ea4d2dc26fac220c3e70eab778e5b48e8fb7d45338ec5d0f68016a870f
LIST
# the installer and its builder (Unicorn is loaded into their process): their sources
build/gen-venv/Scripts/python.exe -I - "$(cygpath -w "$D/sources/installer-source.zip")" <<'EOF'
import glob, sys, zipfile
fs = sorted(glob.glob('tools/installer/*')) + ['LICENSE', 'Makefile', 'docs/icon/icon.ico',
                                                  'runtime/game_addresses/romfs_files.h',  # (installer.c includes it)
                                                  'runtime/gamebuild_jobs.h',  # (and this)
                                                  'runtime/log_redact.c', 'runtime/log_redact.h',  # (and these)
                                                  'runtime/platform/win_machine.h']
with zipfile.ZipFile(sys.argv[1], 'w', zipfile.ZIP_DEFLATED) as z:
    for f in fs:
        z.write(f, 'installer-source/' + f.replace('\\', '/'))
EOF
INSIDE="installer-source.zip mingw-w64-unicorn-2.1.4-5.src.tar.zst mingw-w64-capstone-5.0.9-1.src.tar.zst mingw-w64-python-lz4-4.4.5-3.src.tar.zst ffmpeg-9.0.2.tar.xz"
[ "$(ls "$D/sources" | sort | tr '\n' ' ')" = "$(echo $INSIDE | tr ' ' '\n' | sort | tr '\n' ' ')" ] || \
    { echo "licenses: sources/ should have exactly: $INSIDE"; exit 1; }

# licenses/SOURCES.txt: where the source code of each part is. Every DLL from MSYS2 (next to smrpg-recomp.exe and in
# builder\: the same file as in /ucrt64/bin) and what builder\ and the installer take from MSYS2 without being DLLs (the
# CRT, libgcc, winpthreads, the headers, clang's headers, lld, zstd inside the installer) goes to its MSYS2 source package
# (base and version, from pacman's database). Those of builder\ and of the installer (the GPL 2 program) and the LGPL/GPL
# ones next to smrpg-recomp.exe must be attached to the release (third_party_sources.txt); the permissive ones that only go
# with smrpg-recomp.exe are listed with their address.
M=tools/installer/third_party_sources.txt
PERMISSIVE=" mingw-w64-sdl3 mingw-w64-opus mingw-w64-shaderc mingw-w64-glslang mingw-w64-spirv-tools "
pkg_base() {  # <pacman database folder> -> <base>-<version>, the name of its source package
    echo "$(awk '/%BASE%/{getline; print}' "$1/desc")-$(awk '/%VERSION%/{getline; print}' "$1/desc")"
}
declare -A OWNER ATTACH LINK
while IFS=: read -r f path; do OWNER[${path##*/}]=${f%/files}; done \
    < <(grep -H '^ucrt64/bin/[^/]*\.dll$' /var/lib/pacman/local/mingw-w64-ucrt-x86_64-*/files)
for dll in "$1"/*.dll "$1"/builder/*.dll "$1"/builder/python/*.dll; do  # (python\: libpython3.14 and its DLLs)
    n=${dll##*/}
    # (not MSYS2's: FFmpeg, AMD's, lsfg, builder.dll. The shell opens the files: a cmp from outside MSYS2, Git's, may come
    # first in the PATH and not see /ucrt64)
    [ -n "${OWNER[$n]:-}" ] && [ "$(sha256sum < "$dll")" = "$(sha256sum < "/ucrt64/bin/$n")" ] || continue
    b=$(pkg_base "${OWNER[$n]}")
    case "$dll" in
        */builder/*) ATTACH[$b]=1 ;;
        *) if [[ "$PERMISSIVE" == *" ${b%-*-*} "* ]]; then LINK[$b]=1; else ATTACH[$b]=1; fi ;;
    esac
done
for p in crt headers winpthreads gcc clang lld zstd glslang spirv-tools; do  # (glslang, SPIRV-Tools: in libshaderc_shared)
    d=$(ls -d /var/lib/pacman/local/mingw-w64-ucrt-x86_64-$p-[0-9]* 2>/dev/null | head -1)
    [ -n "$d" ] || { echo "licenses: MSYS2's $p is not installed"; exit 1; }
    case $p in glslang|spirv-tools) LINK[$(pkg_base "$d")]=1 ;; *) ATTACH[$(pkg_base "$d")]=1 ;; esac
done
for b in "${!ATTACH[@]}"; do
    grep -q "^$b\.src\.tar\.zst " $M || { echo "licenses: $b (MSYS2) is not in $M: add its source package, checked" \
        "against MSYS2's signature (that file says how), and run make release-sources"; exit 1; }
done
for b in $(awk '/^mingw-w64-/ {sub(/\.src\.tar\.zst$/, "", $1); print $1}' $M); do
    [ -n "${ATTACH[$b]:-}" ] || { echo "licenses: $M has $b, which nothing that is distributed comes from (another" \
        "version installed?)"; exit 1; }
done
grep -q "^mingw-w64-python-$PYVER-" $M || { echo "licenses: Python $PYVER's source is not in $M"; exit 1; }
# (in builder\python: only these DLLs and extension modules, whose source is accounted for: the MSYS2 ones above, Python's
# (its source package, attached), Unicorn's and Capstone's (theirs, in sources\) and lz4's (its own, in sources\))
extra=$(cd "$1/builder/python" && find . -iname '*.dll' -o -iname '*.pyd' | sed 's|^\./||' | grep -vxE \
    'lib(python3\.14|gcc_s_seh-1|winpthread-1|ffi-8|z-1)\.dll|lib/python3\.14/lib-dynload/[_a-z]+\.cp314-mingw_x86_64_ucrt_gnu\.pyd|lib/python3\.14/site-packages/unicorn/lib/libunicorn\.dll|lib/python3\.14/site-packages/capstone/lib/libcapstone\.dll|lib/python3\.14/site-packages/lz4/(block/_block|frame/_frame|_version)\.cp314-mingw_x86_64_ucrt_gnu\.pyd' || true)
[ -z "$extra" ] || { echo "licenses: unexpected in builder\\python: $extra (where is its source code?)"; exit 1; }
REL=https://github.com/ElKiro1311/smrpg-recompiled/releases/tag/${APP_VER:?APP_VER (the version) is needed}
{
    t="SMRPG Recomp $APP_VER: where the source code of each part is"
    echo "$t"
    echo "$t" | sed 's/./=/g'
    echo "The installer is distributed under the GPL 2, as Unicorn is loaded into its process (README-LICENSES.txt): the"
    echo "complete source code of everything that runs in that process (the .exe, also as builder\\prepare.exe, and"
    echo "builder\\) goes with it, and so does that of the LGPL/GPL libraries next to smrpg-recomp.exe."
    echo
    echo "In this folder (sources\\):"
    echo "  installer-source.zip   the installer (builder\\prepare.exe too) and its builder (builder.dll), with the Makefile"
    echo "                         and the scripts that build them (the code of the whole port is the release's \"Source code\")"
    echo "  mingw-w64-unicorn-2.1.4-5.src.tar.zst     Unicorn 2.1.4 (libunicorn.dll and its Python bindings)"
    echo "  mingw-w64-capstone-5.0.9-1.src.tar.zst    Capstone 5.0.9 (libcapstone.dll and its Python bindings)"
    echo "  mingw-w64-python-lz4-4.4.5-3.src.tar.zst  lz4 4.4.5 (the Python bindings, with the LZ4 library)"
    echo "    (in builder\\python\\lib\\python3.14\\site-packages: MSYS2's source packages, with its patches and recipes)"
    echo "  ffmpeg-9.0.2.tar.xz    FFmpeg 9.0.2 (avcodec, avformat, avutil and swscale, next to smrpg-recomp.exe; LGPL)"
    echo "The generator's code is in builder\\python\\gen, as it is."
    echo
    echo "Attached to this version's release, next to the installer:"
    echo "  $REL"
    while read -r file sha url what; do
        case "$file" in ''|'#'*) continue ;; esac
        echo "  source-$file"
        echo "    $what"
        echo "    sha256 $sha"
        echo "    from $url"
    done < $M
    echo "  (MSYS2's are its source packages: the upstream code with MSYS2's patches and build recipe.)"
    echo
    echo "Permissive licenses, only next to smrpg-recomp.exe (no source code has to go with them): their MSYS2 source"
    echo "packages are"
    for b in $(printf '%s\n' "${!LINK[@]}" | sort); do echo "  https://repo.msys2.org/mingw/sources/$b.src.tar.zst"; done
} > "$D/SOURCES.txt"
echo "licenses: $(ls "$D" | wc -l) files, sources: $(ls "$D/sources" | tr '\n' ' '), $(grep -c '^mingw-w64-' $M) attached"
