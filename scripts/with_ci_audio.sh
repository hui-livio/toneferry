#!/usr/bin/env bash
# Use only a private virtual sink. The policy profile does not enumerate host devices.
set -euo pipefail
runtime=$(mktemp -d /tmp/toneferry-audio.XXXXXXXX)
export HOME="$runtime" XDG_RUNTIME_DIR="$runtime" XDG_CONFIG_HOME="$runtime/config"
export XDG_STATE_HOME="$runtime/state" XDG_CACHE_HOME="$runtime/cache"
export PIPEWIRE_RUNTIME_DIR="$runtime" PIPEWIRE_REMOTE=pipewire-0
export TONEFERRY_TEST_PIPEWIRE_SOCKET="$runtime/$PIPEWIRE_REMOTE"
pids=()
cleanup() {
    if (( ${#pids[@]} )); then
        kill "${pids[@]}" 2>/dev/null || :
        wait "${pids[@]}" 2>/dev/null || :
    fi
    rm -rf -- "$runtime"
}
trap 'cleanup' EXIT
mkdir -p "$XDG_CONFIG_HOME/pipewire/pipewire.conf.d"
config="$XDG_CONFIG_HOME/pipewire/pipewire.conf.d/ci.conf"
if [[ ${1:-} == --pcm-fifo ]]; then
    shift
    export TONEFERRY_TEST_PCM_FIFO="$runtime/output.pcm"
    cat >"$config" <<CONF
context.modules = [
  { name = libpipewire-module-pipe-tunnel
    args = {
      tunnel.mode = sink
      pipe.filename = "$TONEFERRY_TEST_PCM_FIFO"
      audio.format = S16LE
      audio.rate = 48000
      audio.position = [ FL FR ]
      stream.props = { node.name = toneferry_ci }
    }
  }
]
CONF
else
    cat >"$config" <<'CONF'
context.objects = [
  { factory = adapter args = {
      factory.name = support.null-audio-sink
      node.name = toneferry_ci
      media.class = Audio/Sink
      audio.position = [ FL FR ]
  } }
]
CONF
fi
pipewire >"$runtime/pipewire.log" 2>&1 &
pids+=("$!")
for _ in {1..100}; do
    if [[ -S $TONEFERRY_TEST_PIPEWIRE_SOCKET ]]; then break; fi
    sleep 0.1
done
wireplumber -p policy >"$runtime/policy.log" 2>&1 &
pids+=("$!")
for _ in {1..100}; do
    if wpctl inspect @DEFAULT_AUDIO_SINK@ 2>/dev/null | grep -F 'node.name = "toneferry_ci"' >/dev/null; then
        "$@"
        exit 0
    fi
    sleep 0.1
done
cat "$runtime/pipewire.log" "$runtime/policy.log" >&2
echo 'Private PipeWire output did not become ready' >&2
exit 1
