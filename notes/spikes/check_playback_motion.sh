#!/usr/bin/env bash
# en: Run under scripts/with_ci_audio.sh on XCB or Wayland. Never fall back to a host sink.
# zh_CN: 在 XCB 或 Wayland 上通过 scripts/with_ci_audio.sh 运行，不回退到宿主输出。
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
test_command=(build/release/toneferry_desktop_local_playback_tests 'UI-14 route indicator*' --rng-seed 2858949179)
if [[ ${2:-xcb} == wayland ]]; then
    # en: Pass an absolute display socket because the audio wrapper replaces XDG_RUNTIME_DIR.
    # zh_CN: 私有音频脚本替换了 XDG_RUNTIME_DIR，须传入显示套接字的绝对路径。
    [[ ${WAYLAND_DISPLAY:-} == /* && -S $WAYLAND_DISPLAY ]] || {
        echo 'Set WAYLAND_DISPLAY to the absolute Wayland socket path before starting the audio wrapper.' >&2
        exit 2
    }
    unset WAYLAND_SOCKET
    export QT_QPA_PLATFORM=wayland
    timeout 60 env WAYLAND_DEBUG=client "${test_command[@]}" 2>&1 |
        python3 notes/spikes/route_frames.py | tee "$run/playback.log"
else
    timeout 60 "${test_command[@]}" 2>&1 | tee "$run/playback.log"
fi
