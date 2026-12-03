#!/bin/bash
# tools/installer/release_sources.sh <folder>: the source code that is attached to each release next to the installer
# (tools/installer/third_party_sources.txt: the rest of what runs inside the installer's process, a GPL 2 program, and the
# LGPL/GPL libraries next to smrpg-recomp.exe). Downloads what is missing into build/sources/third-party, checks every
# file by the sha256 of the list and puts them in <folder> (hard links: they are big). From the Makefile
# (`make release-sources`).
set -euo pipefail
cd "$(dirname "$0")/../.."
OUT=$1
S=build/sources/third-party
mkdir -p "$S" "$OUT"
n=0
while read -r file sha url what; do
    case "$file" in ''|'#'*) continue ;; esac
    if [ ! -f "$S/$file" ]; then
        echo "release-sources: downloading $file"
        curl -fsSL -o "$S/$file.part" "$url"
        mv "$S/$file.part" "$S/$file"
    fi
    echo "$sha  $S/$file" | sha256sum -c --quiet || { echo "release-sources: $file is not the one in the list"; exit 1; }
    # (attached as source-<file>: RecompLauncher never takes a file with "source" in its name for the game - a .tar.zst
    # without it could pass for a Linux build)
    rm -f "$OUT/source-$file"
    ln "$S/$file" "$OUT/source-$file" 2>/dev/null || cp "$S/$file" "$OUT/source-$file"
    n=$((n + 1))
done < tools/installer/third_party_sources.txt
echo "release-sources: $n files, $(du -ch "$OUT"/* | tail -1 | cut -f1), in $OUT"
