#!/usr/bin/env bash
# This build embeds a test public key. Never publish its binaries or package.
set -euo pipefail
cd "$(dirname "$0")/.."
build="$PWD/build/ci-offline"
unshare --user --map-root-user --net -- true || {
    echo 'Strict acceptance requires isolated user and network namespaces.' >&2
    exit 1
}
export PKG_CONFIG_PATH="${TONEFERRY_LOCAL_FFMPEG_PREFIX:-/opt/local-ffmpeg}/lib/pkgconfig"
test -f "$PKG_CONFIG_PATH/libavformat.pc" || {
    echo 'Prepare the offline FFmpeg prefix with scripts/build_local_ffmpeg.sh first.' >&2
    exit 1
}
provider="$build/independent-provider"
python3 plugins/local_file/package.py --test --output "$provider"
cmake --preset debug -B "$build" -DTONEFERRY_REQUIRE_OFFLINE_ACCEPTANCE=ON -DTONEFERRY_DESKTOP_PIPEWIRE=ON \
    -DTONEFERRY_LOCAL_PROVIDER_ARCHIVE="$provider/local-provider.toneplugin" \
    -DTONEFERRY_LOCAL_PROVIDER_PUBLIC_KEY="$(cat "$provider/test-public-key.hex")"
cmake --build "$build" --parallel "${CMAKE_BUILD_PARALLEL_LEVEL:-4}"
export TONEFERRY_CI_PLAYBACK_LIBRARIES="$build/playback-libs.txt"
rm -f -- "$build/install-inventory.json" "$build/playback-libs.json" "$TONEFERRY_CI_PLAYBACK_LIBRARIES" "$build/ctest.xml"
dbus-run-session -- ./scripts/with_ci_audio.sh python3 tools/check_ci_report.py offline "$build/ctest.xml" \
    --run --test-dir "$build" --parallel 2
prefix=$(mktemp -d)
trap 'rm -rf -- "$prefix"' EXIT
DESTDIR="$prefix" cmake --install "$build" --prefix /usr --component ToneFerryDesktop
python3 scripts/check_release_assets.py --build "$build" --stage "$prefix" --local-codec --test-provider \
    --inventory "$build/install-inventory.json"
python3 tools/check_runtime_dependencies.py "$prefix/usr/bin" --playback "$TONEFERRY_CI_PLAYBACK_LIBRARIES" \
    --local-only --require-phases | tee "$build/runtime-libraries.txt"
