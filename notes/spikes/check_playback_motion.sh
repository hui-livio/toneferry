#!/usr/bin/env bash
# en: Run under scripts/with_ci_audio.sh on XCB. Never fall back to a host sink.
# zh_CN: 在 XCB 上通过 scripts/with_ci_audio.sh 运行，不回退到宿主输出。
set -euo pipefail
if [[ ! -S ${TONEFERRY_TEST_PIPEWIRE_SOCKET:-} ||
      ${PIPEWIRE_RUNTIME_DIR:-}/${PIPEWIRE_REMOTE:-} != "$TONEFERRY_TEST_PIPEWIRE_SOCKET" ]] ||
   ! wpctl inspect @DEFAULT_AUDIO_SINK@ | grep -F 'node.name = "toneferry_ci"' >/dev/null; then
    echo 'Use dbus-run-session -- bash scripts/with_ci_audio.sh bash notes/spikes/check_playback_motion.sh' >&2
    exit 2
fi
out=${1:-build/ux-twelve/playback}
mkdir -p "$out"
run=$(mktemp -d "$out/run.XXXXXXXX")
echo "$run"
export QT_QPA_PLATFORM=xcb QT_STYLE_OVERRIDE=Fusion QT_AUDIO_BACKEND=pipewire PULSE_SERVER=unix:/dev/null
export TONEFERRY_TEST_ROUTE_PLAYBACK=1 TONEFERRY_TEST_ROUTE_TIMING="$run/route"
timeout 60 build/release/toneferry_desktop_local_playback_tests 'UI-14 route indicator*' --rng-seed 2858949179 \
    2>&1 | tee "$run/playback.log"
