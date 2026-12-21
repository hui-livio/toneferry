#!/usr/bin/env bash
# Run input and clipboard automation only inside a private X server and session bus.
set -euo pipefail
app=$(realpath "${1:?Pass the installed toneferry_desktop executable}")
test -x "$app"
# Opening the fixture files starts playback. Require the private null sink wrapper.
if [[ ! -S ${TONEFERRY_TEST_PIPEWIRE_SOCKET:-} ||
      ${PIPEWIRE_RUNTIME_DIR:-}/${PIPEWIRE_REMOTE:-} != "$TONEFERRY_TEST_PIPEWIRE_SOCKET" ]]; then
    echo 'Run through dbus-run-session -- bash scripts/with_ci_audio.sh bash notes/spikes/check_search_ime.sh ...' >&2
    exit 1
fi
export PULSE_SERVER=unix:/dev/null
mkdir -p build
out=$(mktemp -d "$PWD/build/ux-ime.XXXXXXXX")
echo "$out"
home=$(mktemp -d)
trap 'rm -rf -- "$home"' EXIT
unset DISPLAY WAYLAND_DISPLAY DBUS_SESSION_BUS_ADDRESS XAUTHORITY XMODIFIERS AT_SPI_BUS_ADDRESS
export HOME="$home" XDG_CONFIG_HOME="$home/config" XDG_DATA_HOME="$home/data"
export XDG_STATE_HOME="$home/state" XDG_CACHE_HOME="$home/cache" XDG_RUNTIME_DIR="$home/run"
mkdir -m 700 "$XDG_RUNTIME_DIR"
mkdir -p "$XDG_CONFIG_HOME/fcitx5" "$XDG_DATA_HOME/fcitx5/rime"
for dir in first second; do
    mkdir "$HOME/$dir"
    cp assets/audio/sample.flac "$HOME/$dir/same.flac"
done
cat >"$XDG_CONFIG_HOME/fcitx5/profile" <<'PROFILE'
[Groups/0]
Name=Default
Default Layout=us
DefaultIM=rime

[Groups/0/Items/0]
Name=keyboard-us

[Groups/0/Items/1]
Name=rime

[GroupOrder]
0=Default
PROFILE
printf 'patch:\n  schema_list:\n    - schema: luna_pinyin_simp\n' >"$XDG_DATA_HOME/fcitx5/rime/default.custom.yaml"

timeout 60 xvfb-run -a -s '-screen 0 1440x960x24 -nolisten tcp' dbus-run-session -- bash -s -- "$app" "$out" <<'SESSION'
set -euo pipefail
out=$2
export QT_IM_MODULE=fcitx QT_QPA_PLATFORM=xcb QT_STYLE_OVERRIDE=Fusion
openbox --sm-disable >"$out/wm.log" 2>&1 &
wm=$!
fcitx5 --disable=wayland,waylandim >"$out/ime.log" 2>&1 &
ime=$!
cleanup() {
    kill "$wm" "$ime" ${pid:+"$pid"} 2>/dev/null || true
    wait || true
}
trap cleanup EXIT
until fcitx5-remote 2>/dev/null | grep -Eq "^[012]$"; do sleep .1; done
LC_ALL=zh_CN.UTF-8 LANG=zh_CN.UTF-8 LANGUAGE=zh_CN "$1" "$HOME/first/same.flac" "$HOME/second/same.flac" >"$out/app.log" 2>&1 &
pid=$!
until [[ $(xdotool getactivewindow getwindowpid 2>/dev/null || true) == "$pid" ]]; do
    kill -0 "$pid" || exit 1
    sleep .1
done
check_query() {
    printf 'empty' | xclip -selection clipboard
    xdotool key ctrl+a ctrl+c
    for ((i=0; i<30; ++i)); do
        actual=$(xclip -selection clipboard -o 2>/dev/null || true)
        if [[ $actual == "$1" ]]; then printf 'query=%s\n' "$actual"; return 0; fi
        sleep .1
    done
    printf 'expected %s, got %s\n' "$1" "$actual" >&2
    return 1
}

capture() {
    ffmpeg -nostdin -loglevel error -f x11grab -video_size 1440x960 -i "$DISPLAY" -frames:v 1 "$out/$1.png"
}

sleep .5
xdotool key ctrl+k
fcitx5-remote -s keyboard-us
sleep .3
xdotool type --delay 80 seed
check_query seed
xdotool key End
fcitx5-remote -s rime
until [[ $(fcitx5-remote -n) == rime ]]; do sleep .1; done
# Rime initializes its fresh profile asynchronously after reporting the engine name.
sleep 2

xdotool type --delay 120 yin
sleep .3
capture before
xdotool key Escape
sleep .2
capture after
sleep .3
check_query seed
xdotool key ctrl+k ctrl+a BackSpace
xdotool type --delay 120 yinyue
# Allow the separate candidate window to paint before taking evidence.
sleep .5
capture candidates
xdotool key space
sleep .3
check_query 音乐

preview_second() {
    fcitx5-remote -s keyboard-us
    until [[ $(fcitx5-remote -n) == keyboard-us ]]; do sleep .1; done
    xdotool key ctrl+k ctrl+a BackSpace
    xdotool type --delay 80 same
    xdotool key Down Down
    sleep .3
}

# Copying the preview changes the selection, so probe it separately from composition.
preview_second
capture same-preview
check_query 'same.flac — 队列 2'
for action in cancel commit; do
    preview_second
    fcitx5-remote -s rime
    until [[ $(fcitx5-remote -n) == rime ]]; do sleep .1; done
    xdotool type --delay 120 yinyue
    sleep .5
    capture "same-$action-preedit"
    if [[ $action == cancel ]]; then
        xdotool key Escape
        expected=same
    else
        xdotool key space
        expected=same音乐
    fi
    sleep .3
    capture "same-$action-result"
    check_query "$expected"
done
xdotool key alt+F4
wait "$pid"
SESSION
