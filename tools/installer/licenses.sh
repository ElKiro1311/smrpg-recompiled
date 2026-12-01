#!/bin/bash
# tools/installer/licenses.sh <folder that is distributed>: <folder>/licenses with the license texts of everything that goes
# with the program (LICENSES.txt lists them) and the source code of what requires giving it. The generator loads Unicorn
# 2.1.4 (GPL-2.0) into the installer's process, which makes the installer a GPL 2 program: the source code of everything
# that runs in that process goes with it. In licenses/sources: Unicorn's, Capstone's and lz4's (PyPI's sdists, checked by
# their sha256), the installer's and its builder's (tools/installer) and FFmpeg's (LGPL); the generator's goes as it is in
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
# the generator: the embedded Python, Capstone, lz4, Unicorn (all of them in the installer's process: the source code of
# the three packages, PyPI's sdists checked by their sha256, goes in licenses/sources; Python's is attached to the release)
PYVER=3.12.10
build/gen-venv/Scripts/python.exe -I -c "import sys, zipfile; sys.stdout.buffer.write(zipfile.ZipFile(sys.argv[1]).read('LICENSE.txt'))" \
    build/sources/python-$PYVER-embed-amd64.zip > "$D/Python-LICENSE.txt"
cp $VENV/capstone-5.0.9.dist-info/LICENSE.TXT "$D/Capstone-LICENSE.txt"
C=build/sources/capstone-5.0.9.tar.gz
CSHA=0429af292ddc604d3c9344696807e281d5e728db029f00e6a4ea9e3bff1aac9e  # (pypi.org/pypi/capstone/5.0.9/json, the sdist)
[ -f $C ] || { mkdir -p build/sources; curl -fsSL -o $C https://files.pythonhosted.org/packages/source/c/capstone/capstone-5.0.9.tar.gz; }
echo "$CSHA  $C" | sha256sum -c --quiet
cp $C "$D/sources/"  # (with the C code of its library, capstone.dll)
cp "$(ls $VENV/lz4-4.4.5.dist-info/licenses/* | head -1)" "$D/lz4-LICENSE.txt"
# (the one above is that of the Python bindings; the LZ4 library in C inside them is BSD-2: its notice, from its source
# code)
L4=build/sources/lz4-4.4.5.tar.gz
L4SHA=5f0b9e53c1e82e88c10d7c180069363980136b9d7a8306c4dca4f760d60c39f0
[ -f $L4 ] || { mkdir -p build/sources; curl -fsSL -o $L4 https://files.pythonhosted.org/packages/source/l/lz4/lz4-4.4.5.tar.gz; }
echo "$L4SHA  $L4" | sha256sum -c --quiet
tar -xzOf $L4 lz4-4.4.5/lz4libs/lz4.h | awk 'NR==1,/\*\//' > "$D/LZ4-library-BSD-2.txt"
cp $L4 "$D/sources/"
S=build/sources/unicorn-2.1.4.tar.gz
SHA=00567a70e323f749b419cd86bee4f9115beab7ebba32194581c090cbb7c59cff  # (pypi.org/pypi/unicorn/2.1.4/json, the sdist)
[ -f $S ] || { mkdir -p build/sources; curl -fsSL -o $S \
    https://files.pythonhosted.org/packages/b2/1b/b4248aa8422e86de690cf8e85cf8feae4c33405a097d1ebe71570bdaa6f5/unicorn-2.1.4.tar.gz; }
echo "$SHA  $S" | sha256sum -c --quiet
cp $S "$D/sources/"
tar -xzOf $S unicorn-2.1.4/src/qemu/COPYING > "$D/Unicorn-GPL-2.0.txt"
# the installer and its builder (Unicorn is loaded into their process): their sources
build/gen-venv/Scripts/python.exe -I - "$(cygpath -w "$D/sources/installer-source.zip")" <<'EOF'
import glob, sys, zipfile
fs = sorted(glob.glob('tools/installer/*')) + ['LICENSE', 'Makefile', 'docs/icon/icon.ico',
                                                  'runtime/game_addresses/romfs_files.h']  # (installer.c includes it)
with zipfile.ZipFile(sys.argv[1], 'w', zipfile.ZIP_DEFLATED) as z:
    for f in fs:
        z.write(f, 'installer-source/' + f.replace('\\', '/'))
EOF
INSIDE="installer-source.zip unicorn-2.1.4.tar.gz capstone-5.0.9.tar.gz lz4-4.4.5.tar.gz ffmpeg-9.0.2.tar.xz"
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
for dll in "$1"/*.dll "$1"/builder/*.dll; do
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
grep -q "^Python-$PYVER\.tar\.xz " $M || { echo "licenses: Python $PYVER's source is not in $M"; exit 1; }
# (in builder\python, besides the .pyd files of Python's own build: only these DLLs, whose source is accounted for)
extra=$(cd "$1/builder/python" && ls *.dll | grep -vxE 'python3\.dll|python312\.dll|libffi-8\.dll|vcruntime140(_1)?\.dll' || true)
[ -z "$extra" ] || { echo "licenses: unexpected in builder\\python: $extra (where is its source code?)"; exit 1; }
REL=https://github.com/ElKiro1311/smrpg-recompiled/releases/tag/${APP_VER:?APP_VER (the version) is needed}
{
    t="SMRPG Recomp $APP_VER: where the source code of each part is"
    echo "$t"
    echo "$t" | sed 's/./=/g'
    echo "The installer is distributed under the GPL 2, as Unicorn is loaded into its process (README-LICENSES.txt): the"
    echo "complete source code of everything that runs in that process (the .exe and builder\\) goes with it, and so does"
    echo "that of the LGPL/GPL libraries next to smrpg-recomp.exe."
    echo
    echo "In this folder (sources\\):"
    echo "  installer-source.zip   the installer and its builder (builder.dll), with the Makefile and the scripts that"
    echo "                         build them (the code of the whole port is the release's \"Source code\")"
    echo "  unicorn-2.1.4.tar.gz   Unicorn 2.1.4  } builder\\python\\Lib\\site-packages: PyPI's source packages, with the"
    echo "  capstone-5.0.9.tar.gz  Capstone 5.0.9 } C code of unicorn.dll, capstone.dll and of the LZ4 library"
    echo "  lz4-4.4.5.tar.gz       lz4 4.4.5      }"
    echo "  ffmpeg-9.0.2.tar.xz    FFmpeg 9.0.2 (avcodec, avformat, avutil and swscale, next to smrpg-recomp.exe; LGPL)"
    echo "The generator's code is in builder\\python\\gen, as it is."
    echo
    echo "Attached to this version's release, next to the installer:"
    echo "  $REL"
    while read -r file sha url what; do
        case "$file" in ''|'#'*) continue ;; esac
        echo "  $file"
        echo "    $what"
        echo "    sha256 $sha"
        echo "    from $url"
    done < $M
    echo "  (MSYS2's are its source packages: the upstream code with MSYS2's patches and build recipe.)"
    echo
    echo "Not available as source code: vcruntime140.dll and vcruntime140_1.dll in builder\\python, the runtime of"
    echo "Microsoft's C compiler that Python's Windows build comes with (Microsoft's redistributable files, under the"
    echo "conditions at the end of Python-LICENSE.txt)."
    echo
    echo "Permissive licenses, only next to smrpg-recomp.exe (no source code has to go with them): their MSYS2 source"
    echo "packages are"
    for b in $(printf '%s\n' "${!LINK[@]}" | sort); do echo "  https://repo.msys2.org/mingw/sources/$b.src.tar.zst"; done
} > "$D/SOURCES.txt"
echo "licenses: $(ls "$D" | wc -l) files, sources: $(ls "$D/sources" | tr '\n' ' '), $(grep -c '^mingw-w64-\|^Python-\|^cpython-' $M) attached"
