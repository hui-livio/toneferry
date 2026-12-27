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
# FFmpeg embeds configure arguments in each static archive's version.o.
# Stage under a fixed prefix, then let pkg-config locate the actual installation.
./configure --prefix=/usr --disable-autodetect --disable-network --disable-everything \
    --disable-programs --disable-doc --disable-avdevice --disable-avfilter --disable-swscale \
    --disable-debug --enable-pic --enable-decoder=flac --enable-demuxer=flac --enable-parser=flac
make -j"${CMAKE_BUILD_PARALLEL_LEVEL:-4}"
make install DESTDIR="$work/stage"
mkdir -p "$(dirname "$prefix")"
mv -T "$work/stage/usr" "$prefix"
sed -i -e 's|^prefix=.*|prefix=${pcfiledir}/../..|' \
    -e 's|^libdir=.*|libdir=${prefix}/lib|' \
    -e 's|^includedir=.*|includedir=${prefix}/include|' "$prefix"/lib/pkgconfig/*.pc

# Preserve the exact upstream notices and a path-free inventory for the staged desktop.
grep -qx '#define CONFIG_NETWORK 0' config.h
if grep -Eq '^#define CONFIG_[A-Z0-9_]+_PROTOCOL 1$' config_components.h; then
    echo "Unexpected FFmpeg protocol in local-only build" >&2
    exit 1
fi
notices="$prefix/share/licenses/ffmpeg"
install -Dm644 -t "$notices" COPYING.LGPLv2.1 LICENSE.md
{
    printf 'FFmpeg %s\n%s  ffmpeg-9.1.tar.xz\n' "$(cat RELEASE)" "$digest"
    printf 'CONFIG_NETWORK=0\n'
    (cd "$prefix/lib" && sha256sum libavformat.a libavcodec.a libavutil.a libswresample.a)
} > "$notices/local-build.txt"
