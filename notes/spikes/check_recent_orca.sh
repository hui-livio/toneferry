#!/usr/bin/env bash
# en: Run from the repo root with Orca 51 and no speech server. Capture text, never user input.
# zh_CN: 从仓库根目录运行，使用无语音后端的 Orca 51。采集播报文本，不采集用户输入。
set -euo pipefail
self=$(realpath "$0")
steps=3
if [[ -v TONEFERRY_TEST_LONG_HISTORY ]]; then steps=4; fi
if [[ $# == 3 && $1 =~ ^[0-9]+$ ]]; then
    # en: The component starts one probe per key. Home may announce only the list.
    # zh_CN: 组件每次按键启动一个探针。Home 可能只播报列表。
    step=$(wc -l <"$ORCA_RUN/rows")
    "$ORCA_ROW_PROBE" "$@" | tee "$ORCA_RUN/step-$step"
    expected="$2'"
    if (( step % steps == 0 )); then
        # en: For long histories compare speech with the showing subset and retain the real total.
        # zh_CN: 长列表按可见子集核对播报，同时保留实际总数。
        showing=$(sed -n 's/^list=.* showing=//p' "$ORCA_RUN/step-$step")
        (( showing >= 2 ))
        expected="Recent plays List with $showing items'"
    fi
    start=$(cat "$ORCA_RUN/offset")
    for _ in {1..100}; do
        if tail -c +"$start" "$ORCA_RUN/debug" | grep -F "SPEECH OUTPUT: '$expected" >/dev/null; then
            # en: Check the outgoing focus after each route announcement.
            # zh_CN: 每次切页播报后检查离开页面时的焦点。
            if (( step > 0 && step % steps == 0 )); then
                previous=$(sed -n 's/^index=.* selected=1 path=//p' "$ORCA_RUN/step-$((step - 1))")
                [[ -n $previous ]]
                if grep -F "No such object path '$previous'" "$ORCA_RUN/debug" >/dev/null; then
                    echo "Orca lost the previous recent item: $previous" >&2
                    exit 1
                fi
            fi
            echo "$3" >>"$ORCA_RUN/rows"
            echo $(( $(stat -c%s "$ORCA_RUN/debug") + 1 )) >"$ORCA_RUN/offset"
            exit 0
        fi
        sleep .05
    done
    echo "Missing Orca speech text at step $step: $expected" >&2
    exit 1
fi
if [[ ${1:-} == 'desktop recent plays expose*' ]]; then
    orca --debug-file="$ORCA_RUN/debug" >"$ORCA_RUN/orca.log" 2>&1 &
    reader=$!
    trap 'kill "$reader" 2>/dev/null || true; wait "$reader" || true' EXIT
    for _ in {1..100}; do
        kill -0 "$reader"
        if grep -q 'Starting Atspi main event loop' "$ORCA_RUN/debug" 2>/dev/null; then
            TONEFERRY_TEST_ORCA_LOG="$ORCA_RUN/debug" "$ORCA_TEST_BIN" "$1" | tee "$ORCA_RUN/component.log"
            test "$(wc -l <"$ORCA_RUN/rows")" -eq "$((steps * 4))"
            # en: Compare every row across visits, including rows outside the viewport.
            # The UI records the log size immediately before shutdown, while both lists exist.
            # zh_CN: 对照两次访问的所有行，包括视口外的行。界面在关停前、两份列表仍存在时记录日志大小。
            bytes=$(sed -n 's/^before-shutdown-bytes=//p' "$ORCA_RUN/component.log")
            [[ $bytes =~ ^[1-9][0-9]*$ ]]
            head -c "$bytes" "$ORCA_RUN/debug" >"$ORCA_RUN/live"
            for first in 0 "$steps"; do
                for step in "$first" "$((first + 2 * steps))"; do
                    sed -n 's/^index=.* path=//p' "$ORCA_RUN/step-$step" >"$ORCA_RUN/paths-$step"
                    test -s "$ORCA_RUN/paths-$step"
                done
                diff -u "$ORCA_RUN/paths-$first" "$ORCA_RUN/paths-$((first + 2 * steps))"
                while read -r path; do
                    if grep -F "No such object path '$path'" "$ORCA_RUN/live" >/dev/null; then
                        echo "Orca lost a recent item before shutdown: $path" >&2
                        exit 1
                    fi
                done <"$ORCA_RUN/paths-$first"
            done
            # en: The two views keep distinct accessible objects for the same queue item.
            # Qt's AT-SPI bridge uses each accessible ID as the final path component.
            # zh_CN: 两个视图对同一队列项各有独立的无障碍对象。Qt 的 AT-SPI 桥用对象 ID 作为路径末段。
            mapfile -t ids < <(sed -n 's/^queue-first-id=\([0-9][0-9]*\)$/\1/p' "$ORCA_RUN/component.log")
            [[ ${#ids[@]} == 2 && ${ids[0]} != "${ids[1]}" ]]
            for id in "${ids[@]}"; do
                if grep -F "No such object path '/org/a11y/atspi/accessible/$id'" "$ORCA_RUN/debug" >/dev/null; then
                    echo "Orca lost the first queue item: $id" >&2
                    exit 1
                fi
            done
            exit 0
        fi
        sleep .1
    done
    exit 1
fi
if [[ ${1:-} == --display ]]; then
    openbox --sm-disable >"$ORCA_RUN/openbox.log" 2>&1 &
    wm=$!
    trap 'kill "$wm" 2>/dev/null || true' EXIT
    bash notes/spikes/check_recent_atspi.sh "$self" "$self"
    exit 0
fi
# en: Do not start an audible backend or attach to an existing display.
# zh_CN: 不启动有声后端，不连接已有显示会话。
python3 - <<'PY'
import gi
import importlib.util
if importlib.util.find_spec("speechd"):
    raise SystemExit("Use a test environment without Speech Dispatcher or Spiel")
try:
    gi.require_version("Spiel", "1.0")
except ValueError:
    pass
else:
    raise SystemExit("Use a test environment without Spiel")
PY
export ORCA_RUN ORCA_ROW_PROBE ORCA_TEST_BIN
ORCA_ROW_PROBE=$(realpath -e "${1:?Pass the compiled check_search_atspi probe}")
ORCA_TEST_BIN=$(realpath -e "${2:-build/release/toneferry_desktop_local_playback_tests}")
ORCA_RUN=$(mktemp -d "$(dirname "$ORCA_ROW_PROBE")/orca.XXXXXXXX")
echo "$ORCA_RUN"
unset WAYLAND_DISPLAY XAUTHORITY DBUS_SESSION_BUS_ADDRESS AT_SPI_BUS_ADDRESS XMODIFIERS
export HOME="$ORCA_RUN" XDG_CONFIG_HOME="$ORCA_RUN/config" XDG_DATA_HOME="$ORCA_RUN/data"
export XDG_STATE_HOME="$ORCA_RUN/state" XDG_CACHE_HOME="$ORCA_RUN/cache"
export TONEFERRY_TEST_ORCA=1 GSETTINGS_BACKEND=memory TONEFERRY_TEST_RECENT_PLATFORM=xcb LC_ALL=C.UTF-8 LANGUAGE=en
touch "$ORCA_RUN/rows"
echo 1 >"$ORCA_RUN/offset"
xvfb-run -a -s '-screen 0 1440x960x24 -nolisten tcp' "$self" --display
grep -F 'SPEECH OUTPUT:' "$ORCA_RUN/debug"
