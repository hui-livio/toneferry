#!/usr/bin/env bash
# Build from a previously obtained upstream tarball. No network access during the build.
set -euo pipefail
archive=$(realpath "${1:?Expected ffmpeg-9.1.tar.xz}")
prefix=$(realpath -m "${2:?Expected an empty install prefix}")
if [[ -e "$prefix" ]]; then
    echo "Choose a new FFmpeg prefix to avoid mixing codec builds." >&2
    exit 1
fi
digest=1a4d394ae63d190a526cd052eb4415c156b5c5e2df37efab41a7de0b8fde2433
echo "$digest  $archive" | sha256sum --check -
work=$(mktemp -d)
trap 'rm -rf -- "$work"' EXIT
tar -xf "$archive" -C "$work"
cd "$work/ffmpeg-9.1"
./configure --prefix="$prefix" --disable-autodetect --disable-network --disable-everything \
    --disable-programs --disable-doc --disable-avdevice --disable-avfilter --disable-swscale \
    --disable-debug --enable-pic --enable-decoder=flac --enable-demuxer=flac --enable-parser=flac
make -j"${CMAKE_BUILD_PARALLEL_LEVEL:-4}"
make install
