#!/usr/bin/env bash
# Destructive node operations are restricted to the disposable server.
set -euo pipefail
cd "$(dirname "$0")/../.."
dbus-run-session -- scripts/with_ci_audio.sh timeout 20 bash -s -- "$@" <<'PRIVATE'
set -euo pipefail
cd "$XDG_RUNTIME_DIR"
[[ -S $TONEFERRY_TEST_PIPEWIRE_SOCKET && $TONEFERRY_TEST_PIPEWIRE_SOCKET == "$PWD/$PIPEWIRE_REMOTE" ]]
initial=$(wpctl inspect @DEFAULT_AUDIO_SINK@ 2>/dev/null)
grep -Fq 'node.name = "toneferry_ci"' <<<"$initial"
primary=$(sed -n 's/^id \([0-9]*\),.*/\1/p' <<<"$initial")
[[ $primary =~ ^[0-9]+$ ]]
wpctl set-default "$primary"
create_sink() {
    pw-cli create-node adapter '{ factory.name = support.null-audio-sink node.name = toneferry_headphones node.description = Headphones media.class = Audio/Sink audio.position = [ FL FR ] object.linger = true priority.session = 1 }'
}
create_sink
stdbuf -oL pw-link -lm >links &
monitor=$!
trap 'kill "$monitor" 2>/dev/null || :; cat links' EXIT
if [[ ${2:-} == evidence ]]; then
    python3 "$3" "$1" --fixture --device toneferry_headphones &
else
    "$1" '[pw-route]' &
fi
player=$!
until [[ -f playing ]] && grep -q 'toneferry_headphones:playback_FR' links; do
    kill -0 "$monitor"
    kill -0 "$player"
    sleep .05
done
headphone_id() {
    pw-dump | python3 -c '
import json, sys
node, = [n["id"] for n in json.load(sys.stdin) if n["type"] == "PipeWire:Interface:Node"
         and n["info"]["props"].get("node.name") == "toneferry_headphones"]
print(node)'
}
id=$(headphone_id)
[[ $id =~ ^[0-9]+$ ]]
pw-cli destroy "$id"
until [[ -f detached ]]; do
    kill -0 "$monitor"
    kill -0 "$player"
    sleep .05
done
create_sink
wait "$player"
kill -0 "$monitor"
grep -q '^-toneferry_headphones:playback_FR' links
if grep -q 'toneferry_ci:playback_' links; then
    echo 'Fixed stream reached the default output' >&2
    exit 1
fi
if [[ ${2:-} == evidence ]]; then exit 0; fi
# Only allow default playback after checking the fixed stream for fallback.
"$1" '[pw-default]' &
player=$!
until [[ -f default-playing ]]; do
    kill -0 "$player"
    sleep .05
done
if [[ ${2:-} == session ]]; then
    # Verify a policy change while both sinks are alive, then removal of the new default.
    id=$(headphone_id)
    [[ $id =~ ^[0-9]+$ ]]
    wpctl set-default "$id"
    until [[ -f default-switched ]]; do
        kill -0 "$player"
        sleep .05
    done
    pw-link -l | grep -F 'toneferry_headphones:playback_FR' >/dev/null
    pw-cli destroy "$id"
else
    pw-cli destroy "$primary"
fi
wait "$player"
PRIVATE
