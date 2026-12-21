#!/usr/bin/env bash
# en: Isolate keyboard events and the accessibility bus. No speech service is launched.
# zh_CN: 隔离键盘事件和无障碍总线，不启动语音服务。
set -euo pipefail
app=$(realpath "${1:?Pass the installed desktop executable}")
probe=$(realpath "${2:?Pass the compiled check_search_atspi probe}")
out=$(mktemp -d "$(dirname "$probe")/logs.XXXXXXXX")
echo "$out"
home=$(mktemp -d)
trap 'rm -rf -- "$home"' EXIT
unset DISPLAY WAYLAND_DISPLAY DBUS_SESSION_BUS_ADDRESS XAUTHORITY XMODIFIERS AT_SPI_BUS_ADDRESS
export HOME="$home" XDG_CONFIG_HOME="$home/config" XDG_DATA_HOME="$home/data"
export XDG_STATE_HOME="$home/state" XDG_CACHE_HOME="$home/cache" XDG_RUNTIME_DIR="$home/run"
mkdir -m 700 "$XDG_RUNTIME_DIR"
timeout 30 xvfb-run -a -s '-screen 0 1440x960x24 -nolisten tcp' dbus-run-session -- bash -s -- "$app" "$probe" "$out" <<'SESSION'
set -euo pipefail
export QT_QPA_PLATFORM=xcb QT_STYLE_OVERRIDE=Fusion QT_LINUX_ACCESSIBILITY_ALWAYS_ON=1
openbox --sm-disable >"$3/wm.log" 2>&1 &
wm=$!
gdbus call --session --dest org.a11y.Bus --object-path /org/a11y/bus --method org.a11y.Bus.GetAddress >/dev/null
LC_ALL=zh_CN.UTF-8 LANGUAGE=zh_CN LANG=zh_CN.UTF-8 "$1" >"$3/app.log" 2>&1 &
pid=$!
trap 'kill "$pid" "$wm" 2>/dev/null || true; wait || true' EXIT
until [[ $(xdotool getactivewindow getwindowpid 2>/dev/null || true) == "$pid" ]]; do
    kill -0 "$pid"
    sleep .1
done
xdotool key ctrl+k
until "$2" "$pid" ''; do kill -0 "$pid"; sleep .2; done
xdotool type --delay 60 seed
until "$2" "$pid" seed; do kill -0 "$pid"; sleep .2; done
xdotool key ctrl+a BackSpace
until "$2" "$pid" ''; do kill -0 "$pid"; sleep .2; done
SESSION
