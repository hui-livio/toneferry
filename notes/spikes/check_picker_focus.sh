#!/usr/bin/env bash
# en: Trace the in-process Qt picker on a Wayland desktop. No global keyboard input.
# zh_CN: 在 Wayland 桌面跟踪进程内 Qt 选择器，不发送全局按键。
set -euo pipefail
test_bin=${1:-build/release/toneferry_desktop_local_playback_tests}
out=${2:-build/ux-twelve/desktop}
mkdir -p "$out"
run=$(mktemp -d "$out/picker.XXXXXXXX")
echo "$run"
export QT_QPA_PLATFORM=wayland QT_STYLE_OVERRIDE=Fusion
export TONEFERRY_TEST_SEARCH_CAPTURE="$run/search"
# en: Keep only surface relationships, focus transitions and relevant test observations.
# zh_CN: 仅保留窗口关系、焦点转换与相关断言，避免保存完整输入协议日志。
WAYLAND_DEBUG=client timeout 30 "$test_bin" 'desktop search refreshes*' \
    -c 'a second Escape clears the query and permits a fresh selection' \
    -c 'both same-name entries play and editing remains live' --rng-seed 2858949179 -s 2>&1 |
    grep -E 'get_xdg_surface\(|\.get_toplevel\(|xdg_toplevel#[0-9]+\.(set_parent|destroy)\(|wl_keyboard#[0-9]+\.(enter|leave)\(|qWaitForWindowFocused|isSuggestionListOpen|hasFocus\(|isActiveWindow\(|rowCount\(|selected\(\)|popup->currentIndex|FAILED:|All tests passed|assertions:' |
    tee "$run/focus.log"
for row in 1 0; do
    test -s "$run/search-selected-$row.png"
done
grep -q 'All tests passed' "$run/focus.log"
