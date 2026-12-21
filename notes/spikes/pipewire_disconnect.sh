#!/usr/bin/env bash
# Always create a private server before removing any node.
set -euo pipefail
dbus-run-session -- scripts/with_ci_audio.sh timeout 10 bash -s -- "${1:-build/pw-probe}" <<'PRIVATE'
set -euo pipefail
probe=$(realpath "$1")
cd "$XDG_RUNTIME_DIR"
initial=$(wpctl inspect @DEFAULT_AUDIO_SINK@ 2>/dev/null)
grep -Fq 'node.name = "toneferry_ci"' <<<"$initial"
id=$(sed -n 's/^id \([0-9]*\),.*/\1/p' <<<"$initial")
[[ $id =~ ^[0-9]+$ ]]
pw-cli create-node adapter '{ factory.name = support.null-audio-sink node.name = toneferry_backup media.class = Audio/Sink audio.position = [ FL FR ] object.linger = true }'

stdbuf -oL pw-link -lm >links &
monitor=$!
trap 'kill "$monitor" 2>/dev/null || :; cat result links' EXIT
"$probe" --continuous 2>result &
stream=$!
until grep -q 'ready for removal' result && grep -q 'toneferry_ci:playback_FR' links &&
    pw-link -i | grep -F 'toneferry_backup:playback_FR' >/dev/null; do
    kill -0 "$stream" "$monitor"
    sleep .05
done
pw-cli destroy "$id"
status=0
wait "$stream" || status=$?
[[ $status == 1 ]]
grep -E '^submitted=[1-9][0-9]* error=defined target not found$' result
until wpctl inspect @DEFAULT_AUDIO_SINK@ 2>/dev/null | grep -F 'node.name = "toneferry_backup"' >/dev/null &&
    grep -q '^-toneferry_ci:playback_FR' links; do
    sleep .05
done
kill -0 "$monitor"
if grep -Fq 'toneferry_backup:' links; then
    echo 'Unexpected link to fallback sink' >&2
    exit 1
fi
echo 'Target removed, backup became default without receiving a link'
PRIVATE
