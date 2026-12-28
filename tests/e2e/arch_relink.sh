#!/usr/bin/env bash
# T13: exercise a trusted release kit with a visibly different, offline FFmpeg build.
set -euo pipefail
if [[ $# != 2 ]]; then
    echo "Usage: $0 ARCH_ROOT TRUSTED_DOWNLOAD_DIR" >&2
    exit 2
fi
base=$(realpath -e "$1")
bundle=$(realpath -e "$2")
cd "$(dirname "$0")/../.."
scripts/prepare_arch_download.sh --release --check "$bundle"
work=$(mktemp -d)
trap 'rm -rf -- "$work"' EXIT
mkdir "$work/app" "$work/out"
bsdtar -xf "$bundle"/*.pkg.tar.zst -C "$work/app"
tar -xf "$bundle/relink.tar" -C "$work"
kit=$work/relink
desktop=$work/app/usr/bin/toneferry_desktop
[[ $(readlink "$work/app/usr/bin/toneferry") == toneferry_desktop ]]
diff -rq "$kit/licenses" "$work/app/usr/share/licenses/toneferry"
(cd "$bundle" && sha256sum *.pkg.tar.zst relink.tar)

# Keep the kit immutable. The linker has no access to the source checkout or original build.
sandbox=(bwrap --unshare-all --die-with-parent --new-session --clearenv --ro-bind /usr /usr
    --symlink /usr/bin /bin --symlink /usr/lib /lib --symlink /usr/lib /lib64
    --dev /dev --proc /proc --tmpfs /tmp --ro-bind "$kit" /kit --bind "$work/out" /out
    --setenv PATH /usr/bin --setenv HOME /tmp --chdir /tmp)
link=("${sandbox[@]}" python3 -I -B /kit/relink_desktop.py)
"${link[@]}" --output /out/original
cmp "$desktop" "$work/out/original"

# Disable assembly only in the disposable recipe. Identical archives would mask ignored replacements.
sed 's|^\./configure |./configure --disable-asm |' "$kit/build_local_ffmpeg.sh" > "$work/out/rebuild.sh"
grep -q '^\./configure --disable-asm ' "$work/out/rebuild.sh"
sources=("$kit"/ffmpeg-*.tar.xz)
[[ ${#sources[@]} == 1 && -f ${sources[0]} ]]
"${sandbox[@]}" --setenv CMAKE_BUILD_PARALLEL_LEVEL "${CMAKE_BUILD_PARALLEL_LEVEL:-4}" \
    bash /out/rebuild.sh "/kit/${sources[0]##*/}" /out/codec >&2
libs=$work/out/codec/lib
for lib in libavformat.a libavcodec.a libavutil.a libswresample.a; do
    (cd "$work" && sha256sum "relink/inputs/$lib" "out/codec/lib/$lib")
    if cmp -s "$kit/inputs/$lib" "$libs/$lib"; then
        echo "Unchanged replacement: $lib" >&2
        exit 1
    fi
    # A partial replacement must fail even when the kit still contains the original library.
    mv "$libs/$lib" "$libs/$lib.saved"
    if "${link[@]}" --codec-dir /out/codec/lib --output /out/unexpected 2>"$work/error"; then
        echo "Accepted missing replacement: $lib" >&2
        exit 1
    fi
    grep -Fq "/out/codec/lib/$lib" "$work/error"
    [[ ! -e "$work/out/unexpected" ]]
    echo "Rejected missing $lib"
    mv "$libs/$lib.saved" "$libs/$lib"
done
"${link[@]}" --codec-dir /out/codec/lib --output /out/replaced
if cmp -s "$desktop" "$work/out/replaced"; then
    echo 'Replacement did not change the desktop' >&2
    exit 1
fi
install -m755 "$work/out/replaced" "$desktop"

# Only the extracted copy runs with the replacement. Check actual PCM, controls and a clean restart.
audio=(bwrap --unshare-all --die-with-parent --new-session --clearenv --ro-bind "$base" /
    --dev /dev --proc /proc --tmpfs /run --tmpfs /tmp --tmpfs /home --dir /home/tester --tmpfs /mnt
    --ro-bind "$work/app" /mnt/app --ro-bind scripts/with_ci_audio.sh /mnt/audio
    --ro-bind tests/e2e/desktop_open.py /mnt/desktop_open.py --ro-bind tests/e2e/desktop_media.py /mnt/media.py
    --ro-bind tests/e2e/arch_first_pcm.py /mnt/measure.py --ro-bind assets/audio/sample.flac /mnt/selected.flac
    --ro-bind tests/fixtures/keyboard_seek.flac /mnt/seek.flac
    --setenv HOME /home/tester --setenv PATH /usr/bin --setenv LANG C.UTF-8
    --chdir /tmp -- dbus-run-session -- /mnt/audio)
for mode in startup running; do
    elapsed=$(timeout 30 "${audio[@]}" --pcm-fifo python3 -B /mnt/measure.py --trial "$mode")
    echo "$mode first PCM: $elapsed ms"
done
timeout 45 "${audio[@]}" python3 -B /mnt/media.py /mnt/app/usr/bin/toneferry /mnt/seek.flac
