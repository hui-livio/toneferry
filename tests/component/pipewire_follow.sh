#!/usr/bin/env bash
# Switch policy only on the disposable two-sink server.
set -euo pipefail
cd "$(dirname "$0")/../.."
dbus-run-session -- scripts/with_ci_audio.sh timeout 20 bash -s -- "$@" <<'PRIVATE'
set -euo pipefail
cd "$XDG_RUNTIME_DIR"
[[ $PIPEWIRE_RUNTIME_DIR == "$PWD" && $PIPEWIRE_REMOTE == pipewire-0 ]]
[[ -S $TONEFERRY_TEST_PIPEWIRE_SOCKET && $TONEFERRY_TEST_PIPEWIRE_SOCKET == "$PWD/$PIPEWIRE_REMOTE" ]]
initial=$(wpctl inspect @DEFAULT_AUDIO_SINK@)
grep -Fq 'node.name = "toneferry_ci"' <<<"$initial"
primary=$(sed -n 's/^id \([0-9]*\),.*/\1/p' <<<"$initial")
[[ $primary =~ ^[0-9]+$ ]]
wpctl set-default "$primary"
pw-cli create-node adapter '{ factory.name = support.null-audio-sink node.name = toneferry_headphones node.description = Headphones media.class = Audio/Sink audio.position = [ FL FR ] object.linger = true priority.session = 1 }'
headphones=$(pw-dump -N | python3 -c '
import json, sys
node, = [n["id"] for n in json.load(sys.stdin) if n["type"] == "PipeWire:Interface:Node"
         and n["info"]["props"].get("node.name") == "toneferry_headphones"]
print(node)')
[[ $headphones =~ ^[0-9]+$ && $headphones != "$primary" ]]

python3 "$2" "$1" --follow toneferry_headphones --fixture &
player=$!
trap 'kill "$player" 2>/dev/null || :' EXIT
# Keep both sinks alive and wait for the probe to verify each route before switching.
switch_after() {
    until [[ -f $1 ]]; do
        kill -0 "$player"
        sleep .05
    done
    wpctl set-default "$2"
}
switch_after follow-initial "$headphones"
switch_after follow-switched "$primary"
wait "$player"
trap - EXIT
PRIVATE
