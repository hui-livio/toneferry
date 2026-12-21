#!/usr/bin/env bash
# This build embeds a test public key. Never publish its binaries or package.
set -euo pipefail
cd "$(dirname "$0")/.."
build="$PWD/build/ci-offline"
unshare --user --map-root-user --net -- true || {
    echo 'Strict acceptance requires isolated user and network namespaces.' >&2
    exit 1
}
cmake --preset debug -B "$build" -DTONEFERRY_REQUIRE_OFFLINE_ACCEPTANCE=ON \
    -DTONEFERRY_LOCAL_PROVIDER_ARCHIVE= -DTONEFERRY_LOCAL_PROVIDER_PUBLIC_KEY=
cmake --build "$build" --target toneferry_offline_fixture --parallel "${CMAKE_BUILD_PARALLEL_LEVEL:-4}"
"$build/toneferry_offline_fixture"
cmake --preset debug -B "$build" -DTONEFERRY_REQUIRE_OFFLINE_ACCEPTANCE=ON \
    -DTONEFERRY_LOCAL_PROVIDER_ARCHIVE="$build/tests/support/test-provider.zip" \
    -DTONEFERRY_LOCAL_PROVIDER_PUBLIC_KEY="$(cat "$build/tests/support/test-public-key.hex")"
cmake --build "$build" --parallel "${CMAKE_BUILD_PARALLEL_LEVEL:-4}"
export TONEFERRY_CI_PLAYBACK_LIBRARIES="$build/playback-libs.txt"
rm -f -- "$TONEFERRY_CI_PLAYBACK_LIBRARIES" "$build/ctest.xml"
dbus-run-session -- ./scripts/with_ci_audio.sh python3 tools/check_ci_report.py offline "$build/ctest.xml" \
    --run --test-dir "$build" --parallel 2
prefix=$(mktemp -d)
trap 'rm -rf -- "$prefix"' EXIT
cmake --install "$build" --prefix "$prefix" --component ToneFerryDesktop
python3 tools/check_runtime_dependencies.py "$prefix/bin" --playback "$TONEFERRY_CI_PLAYBACK_LIBRARIES" \
    --allow-known-qt-network | tee "$build/runtime-libraries.txt"
