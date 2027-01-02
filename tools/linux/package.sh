#!/bin/bash
# tools/linux/package.sh <x86_64|aarch64> (inside a build container, tools/linux/appimage.sh): the program built against
# build/linux/<arch>/deps and the game code generator (tools/linux/gen_helper.sh) put together as one folder, the AppDir,
# packed twice for RecompLauncher's guide ("on Linux, a tarball and an AppImage of the same folder"):
#   build/dist/SMRPG-Recomp-<version>-Linux-x64.AppImage (type 2, appimagetool) and
#   build/dist/SMRPG-Recomp-<version>-Linux-x64.tar.xz   (that folder, as SMRPG-Recomp-<version>-Linux-x64/)
# (arm64: -Linux-arm64). recomplauncher.json (tools/linux/launcher_json.py) at the AppDir's root and so at the top of the
# tarball. usr/bin, where runtime/paths.c rt_resource looks: smrpg-recomp, what --prepare builds the game code with on
# the player's machine (runtime/gamebuild.c: lasgen/, zig/ from tools/fetch_zig.sh, gamelib-src/ with
# tools/game_overrides.c), the icon and the fonts; usr/lib: the libraries from deps/ only - glibc, libstdc++, the Vulkan
# loader and the GPU drivers are the system's (a bundled loader would not find the player's drivers); licenses/ (with
# the source code that must go with it: tools/linux/licenses.sh). Nothing of the game: --prepare copies the player's own
# copy into the data folder and builds its code there.
set -euo pipefail
cd "$(dirname "$0")/../.."
ARCH=$1
L=$PWD/build/linux/$ARCH
P=$L/deps
B=$L/game
APPDIR=$L/AppDir
VERSION=$(sed -n 's/^#define APP_VERSION "\(.*\)"/\1/p' runtime/app_name.h)
case $ARCH in x86_64) SYS=Linux-x64 ;; aarch64) SYS=Linux-arm64 ;; *) echo "unknown arch $ARCH"; exit 1 ;; esac
NAME=SMRPG-Recomp-$VERSION-$SYS
OUT=build/dist/$NAME.AppImage
TARBALL=build/dist/$NAME.tar.xz
JOBS=$(nproc)

tools/linux/build_deps.sh "$ARCH"

if [ "$ARCH" != "$(uname -m)" ]; then
    : "${SYSROOT:?cross build: SYSROOT (the arm64 root filesystem)}"
    MAKEARGS=(ARCH="$ARCH" SYSROOT="$SYSROOT")
else
    MAKEARGS=(ARCH="$ARCH")
fi

# the program alone (the game code is built on the player's machine)
make -j"$JOBS" B="$B" DEPS="$P" SHADERC=-lshaderc_shared "${MAKEARGS[@]}" "$B/smrpg-recomp"
syms=$(nm "$B/smrpg-recomp")
if printf '%s\n' "$syms" | grep ' f_70' >/dev/null; then echo "$B/smrpg-recomp has game code linked in"; exit 1; fi
ZIG_TARGET=$ARCH-linux tools/fetch_zig.sh

# ---- AppDir
rm -rf "$APPDIR" && mkdir -p "$APPDIR/usr/bin/gamelib-src" "$APPDIR/usr/lib"
cp "$B/smrpg-recomp" "$APPDIR/usr/bin/"
llvm-strip --strip-debug "$APPDIR/usr/bin/smrpg-recomp"  # (symbols stay: crash backtraces name functions)
cp docs/icon/icon_512.png "$APPDIR/usr/bin/icon.png"
cp third_party/fonts/Baloo2/Baloo2-SemiBold.ttf third_party/fonts/BIZUDPGothic/BIZUDPGothic-Regular.ttf \
   third_party/fonts/DejaVu/DejaVuSans.ttf third_party/fonts/DejaVu/DejaVuSans-Bold.ttf "$APPDIR/usr/bin/"
[ -x "$L/helper/lasgen/lasgen" ] || { echo "no game code generator: tools/linux/gen_helper.sh $ARCH first"; exit 1; }
cp -R "$L/helper/lasgen" build/zig "$APPDIR/usr/bin/"
cp runtime/cpu.h runtime/simd.h runtime/simd_fp.h runtime/gamelib.h tools/gamelib_entry.c runtime/hle/hle_symbols.txt \
   tools/game_overrides.c "$APPDIR/usr/bin/gamelib-src/"
cp tools/linux/AppRun "$APPDIR/" && chmod +x "$APPDIR/AppRun"
cp tools/linux/smrpg-recomp.desktop "$APPDIR/"
cp docs/icon/icon_512.png "$APPDIR/smrpg-recomp.png" && ln -sf smrpg-recomp.png "$APPDIR/.DirIcon"
sed "s/@VERSION@/$VERSION/" tools/linux/README-linux.txt > "$APPDIR/README.txt"
sed "s/@VERSION@/$VERSION/" tools/linux/LEEME-linux.txt > "$APPDIR/LEEME.txt"
python3 tools/linux/launcher_json.py "$APPDIR/recomplauncher.json"

# libraries: what smrpg-recomp needs (DT_NEEDED, recursively) that deps/ provides; anything else must be a system one
needed() { readelf -d "$1" | sed -n 's/.*(NEEDED).*\[\(.*\)\]/\1/p'; }
SYSTEM_LIBS='^(libc|libm|libdl|libpthread|librt|libresolv|libstdc\+\+|libgcc_s|libvulkan)\.so|^ld-linux'
todo=("$APPDIR/usr/bin/smrpg-recomp")
while [ ${#todo[@]} -gt 0 ]; do
    f=${todo[0]}; todo=("${todo[@]:1}")
    deps=$(needed "$f")
    for n in $deps; do
        [ -e "$APPDIR/usr/lib/$n" ] && continue
        if [ -e "$P/lib/$n" ]; then
            cp -L "$P/lib/$n" "$APPDIR/usr/lib/$n"
            patchelf --set-rpath '$ORIGIN' "$APPDIR/usr/lib/$n"
            todo+=("$APPDIR/usr/lib/$n")
        elif ! [[ $n =~ $SYSTEM_LIBS ]]; then
            echo "package: $(basename "$f") needs $n, neither bundled nor a base system library"; exit 1
        fi
    done
done
patchelf --set-rpath '$ORIGIN/../lib' "$APPDIR/usr/bin/smrpg-recomp"
libs=$(ls "$APPDIR/usr/lib")
if printf '%s\n' "$libs" | grep -iE 'x264|x265|xvid|postproc|vulkan'; then  # (no GPL codecs, no Vulkan loader)
    echo "package: library that must not ship"; exit 1
fi
echo "bundled: $(ls "$APPDIR/usr/lib" | tr '\n' ' ')"
tools/linux/licenses.sh "$APPDIR" "$VERSION"
# nothing of the game, no keys, no path of the machine that built it
forbidden=$(find "$APPDIR" -iname 'lasgame*' -o -iname '*.keys' -o -iname 'extracted' -o -iname 'romfs' -o -iname 'main.npdm')
if [ -n "$forbidden" ]; then
    echo "package: forbidden file in AppDir:" >&2
    echo "$forbidden" >&2
    exit 1
fi
leaked=$(grep -rlaF -e "$PWD" "$APPDIR") || [ $? -eq 1 ]
if [ -n "$leaked" ]; then
    echo "package: build path found in AppDir:" >&2
    echo "$leaked" >&2
    exit 1
fi

# ---- the tarball: the same folder, as <name>/
mkdir -p build/dist && rm -f "$TARBALL"
tar -C "$L" --transform "s|^AppDir|$NAME|" --owner=0 --group=0 --numeric-owner --sort=name \
    -cJf "$TARBALL" AppDir
ls -la "$TARBALL"

# ---- AppImage (appimagetool runs extracted: no FUSE in the container)
fetch() {  # url sha256 file
    [ -f "build/linux/src/$3" ] || { curl -fsSL -o "build/linux/src/$3.part" "$1" && mv "build/linux/src/$3.part" "build/linux/src/$3"; }
    echo "$2  build/linux/src/$3" | sha256sum -c --quiet
}
# (appimagetool for the machine this runs on - the container's arch, not necessarily the AppImage's)
HOST=$(uname -m)
case $HOST in
    x86_64) fetch https://github.com/AppImage/appimagetool/releases/download/1.9.1/appimagetool-x86_64.AppImage \
                  ed4ce84f0d9caff66f50bcca6ff6f35aae54ce8135408b3fa33abfc3cb384eb0 appimagetool-x86_64.AppImage ;;
    aarch64) fetch https://github.com/AppImage/appimagetool/releases/download/1.9.1/appimagetool-aarch64.AppImage \
                   f0837e7448a0c1e4e650a93bb3e85802546e60654ef287576f46c71c126a9158 appimagetool-aarch64.AppImage ;;
    *) echo "no appimagetool for $HOST"; exit 1 ;;
esac
case $ARCH in
    x86_64) fetch https://github.com/AppImage/type2-runtime/releases/download/20251108/runtime-x86_64 \
                  2fca8b443c92510f1483a883f60061ad09b46b978b2631c807cd873a47ec260d runtime-x86_64 ;;
    aarch64) fetch https://github.com/AppImage/type2-runtime/releases/download/20251108/runtime-aarch64 \
                   00cbdfcf917cc6c0ff6d3347d59e0ca1f7f45a6df1a428a0d6d8a78664d87444 runtime-aarch64 ;;
esac
chmod +x "build/linux/src/appimagetool-$HOST.AppImage"
rm -f "$OUT"
APPIMAGE_EXTRACT_AND_RUN=1 ARCH=$ARCH "build/linux/src/appimagetool-$HOST.AppImage" --no-appstream \
    --runtime-file "build/linux/src/runtime-$ARCH" "$APPDIR" "$OUT"
ls -la "$OUT"
