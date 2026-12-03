#!/bin/bash
# tools/linux/licenses.sh <AppDir> <version> (tools/linux/package.sh, in the build container): <AppDir>/licenses with
# the license texts of everything that goes with the Linux build, and the source code that must go with it, as
# tools/installer/licenses.sh does for Windows. The game code generator (usr/bin/lasgen, frozen by PyInstaller) loads
# Unicorn 2.1.4 (GPL-2.0), which makes it a GPL 2 program: the source of what is frozen into it goes in licenses/sources
# (Unicorn, Capstone, lz4 and PyInstaller, its bootloader included: PyPI's source archives, checked by sha256; the
# generator itself, tools/*.py, is the release's "Source code"), and so does FFmpeg's (LGPL 2.1, usr/lib). The rest is
# under permissive licenses: their texts.
set -euo pipefail
cd "$(dirname "$0")/../.."
A=$1 VERSION=$2
L=$(dirname "$A")  # (build/linux/<arch>: the AppDir is its AppDir/)
W=$L/deps-build
V=$L/gen-venv
D=$A/licenses
S=build/linux/src
rm -rf "$D" && mkdir -p "$D/sources" "$S"

cp LICENSE "$D/LAS-Recomp-LICENSE.txt"
cp third_party/fonts/Baloo2/OFL.txt "$D/Baloo2-OFL.txt"
cp third_party/fonts/BIZUDPGothic/OFL.txt "$D/BIZUDPGothic-OFL.txt"
cp third_party/fonts/DejaVu/LICENSE "$D/DejaVu-LICENSE.txt"
cp "$W/sdl/LICENSE.txt" "$D/SDL3-LICENSE.txt"
cp "$W/ffmpeg/COPYING.LGPLv2.1" "$D/FFmpeg-COPYING.LGPLv2.1.txt"
cp "$W/ffmpeg/LICENSE.md" "$D/FFmpeg-LICENSE.md"
cp "$W/opus/COPYING" "$D/Opus-COPYING.txt"
cp "$W/shaderc/LICENSE" "$D/shaderc-LICENSE.txt"
cp "$W/shaderc/third_party/glslang/LICENSE.txt" "$D/glslang-LICENSE.txt"
cp "$W/shaderc/third_party/spirv-tools/LICENSE" "$D/SPIRV-Tools-LICENSE.txt"
cp "$W/shaderc/third_party/spirv-headers/LICENSE" "$D/SPIRV-Headers-LICENSE.txt"
cp build/zig/LICENSE "$D/zig-LICENSE.txt"
cp /opt/python3.12/lib/python3.12/LICENSE.txt "$D/Python-LICENSE.txt"
site=$(echo "$V"/lib/python3.12/site-packages)
lic() {  # <package dist-info glob> <name>: the license files of a Python package, as <name>-<file>
    local n=0 f
    for f in $site/$1/licenses/* $site/$1/LICENSE* $site/$1/COPYING*; do
        [ -f "$f" ] || continue
        local b; b=$(basename "$f"); b=${b%.txt}; b=${b%.TXT}  # (LICENSE.TXT -> <name>-LICENSE.txt)
        cp "$f" "$D/$2-$b.txt"; n=$((n + 1))
    done
    [ $n -gt 0 ] || { echo "licenses: no license file for $2 in $site/$1"; exit 1; }
}
lic 'capstone-5.0.9.dist-info' Capstone
lic 'lz4-4.4.5.dist-info' lz4
lic 'pyinstaller-6.22.3.dist-info' PyInstaller

# the source code that goes with it (PyPI's source archives and FFmpeg's release, checked by their sha256)
fetch() {  # url sha256 file
    [ -f "$S/$3" ] || { curl -fsSL -o "$S/$3.part" "$1" && mv "$S/$3.part" "$S/$3"; }
    echo "$2  $S/$3" | sha256sum -c --quiet
    cp "$S/$3" "$D/sources/"
}
fetch https://files.pythonhosted.org/packages/b2/1b/b4248aa8422e86de690cf8e85cf8feae4c33405a097d1ebe71570bdaa6f5/unicorn-2.1.4.tar.gz \
      00567a70e323f749b419cd86bee4f9115beab7ebba32194581c090cbb7c59cff unicorn-2.1.4.tar.gz
fetch https://files.pythonhosted.org/packages/39/01/6516910f546fbb996068207b9dd0229b14bc8dae223114d5e0e27d3cad11/capstone-5.0.9.tar.gz \
      0429af292ddc604d3c9344696807e281d5e728db029f00e6a4ea9e3bff1aac9e capstone-5.0.9.tar.gz
fetch https://files.pythonhosted.org/packages/57/51/f1b86d93029f418033dddf9b9f79c8d2641e7454080478ee2aab5123173e/lz4-4.4.5.tar.gz \
      5f0b9e53c1e82e88c10d7c180069363980136b9d7a8306c4dca4f760d60c39f0 lz4-4.4.5.tar.gz
fetch https://files.pythonhosted.org/packages/63/41/f90302845945abd4ed647933ff5ee7c6ac93983187be67f897b6cb613331/pyinstaller-6.22.3.tar.gz \
      05eb2f5615503e72939a7224d68b4aff572c6b0438ee4a17d0a4b481f399362d pyinstaller-6.22.3.tar.gz
fetch https://ffmpeg.org/releases/ffmpeg-9.0.2.tar.xz \
      8c3850283eb25fa026482078a04051e0be17347b09ef81a0849bec15a96e002e ffmpeg-9.0.2.tar.xz
# (Unicorn's wheel has no license file: the texts from its source archive. The engine is QEMU's, GPL 2.)
tar -xzf "$S/unicorn-2.1.4.tar.gz" -O unicorn-2.1.4/src/qemu/COPYING > "$D/Unicorn-COPYING.txt"
tar -xzf "$S/unicorn-2.1.4.tar.gz" -O unicorn-2.1.4/src/CREDITS.TXT > "$D/Unicorn-CREDITS.txt"

REL=https://github.com/ElKiro1311/smrpg-recompiled/releases/tag/$VERSION
cat > "$D/README-LICENSES.txt" <<EOF
SMRPG Recomp $VERSION for Linux: licenses
==========================================

The port (usr/bin/smrpg-recomp, AppRun): MIT, LAS-Recomp-LICENSE.txt; its source code is the release's "Source code"
($REL). No part of the game comes with it: --prepare copies your own copy of the game into the data folder and builds
its code there.

usr/bin/lasgen, the game code generator, is a Python program frozen by PyInstaller. It loads Unicorn (GPL-2.0), so it
is distributed under the GPL 2: the complete source code of what is frozen into it is in sources/ (SOURCES.txt), and
the generator's own code (tools/lifter.py, tools/gen.py and the rest of tools/ that tools/lasgen.spec takes) is in the
release's "Source code". Python: PSF License (Python-LICENSE.txt).

Next to the program:
  usr/lib/libSDL3        SDL 3.4.16, zlib license (SDL3-LICENSE.txt)
  usr/lib/libav*, libsw* FFmpeg 9.0.2, LGPL 2.1 or later, built without GPL parts (FFmpeg-*; its source: sources/)
  usr/lib/libopus        Opus 1.6.1, BSD (Opus-COPYING.txt)
  usr/lib/libshaderc     shaderc 2026.3 with glslang, SPIRV-Tools and SPIRV-Headers inside, Apache 2.0 and BSD-style
                         (shaderc-, glslang-, SPIRV-Tools-, SPIRV-Headers-LICENSE.txt)
  usr/bin/zig            zig 0.17.0 (the compiler --prepare builds the game code with), MIT, with LLVM's clang and lld
                         inside under the Apache 2.0 with LLVM exception (zig-LICENSE.txt)
  usr/bin/lasgen         Python 3.12, PyInstaller 6.22.3 (GPL 2 with its bootloader exception), Unicorn 2.1.4 (GPL 2),
                         Capstone 5.0.9 (BSD), lz4 4.4.5 (BSD)
  fonts                  Baloo 2 and BIZ UDPGothic (SIL Open Font License), DejaVu Sans (DejaVu-LICENSE.txt)
EOF
{
    echo "SMRPG Recomp $VERSION for Linux: where the source code of each part is"
    echo "====================================================================="
    echo "In this folder (sources/), as published by their projects (sha256 checked when this build was made):"
    for f in "$D"/sources/*; do echo "  $(basename "$f")  sha256 $(sha256sum < "$f" | cut -c1-64)"; done
    echo "The port, the generator (tools/) and the scripts that build this folder (tools/linux/): the release's"
    echo "\"Source code\", $REL"
    echo "Permissive licenses (no source code has to go with them): SDL https://github.com/libsdl-org/SDL/releases/tag/release-3.4.16,"
    echo "  Opus https://downloads.xiph.org/releases/opus/opus-1.6.1.tar.gz, shaderc https://github.com/google/shaderc/archive/refs/tags/v2026.3.tar.gz,"
    echo "  zig https://ziglang.org/download/0.17.0/, Python https://www.python.org/downloads/release/python-31215/"
} > "$D/SOURCES.txt"
echo "licenses: $(ls "$D" | wc -l) files, sources: $(ls "$D/sources" | tr '\n' ' ')"
