#!/usr/bin/env bash
# en: Trace the in-process Qt picker on a Wayland desktop. No global keyboard input.
# zh_CN: 在 Wayland 桌面跟踪进程内 Qt 选择器，不发送全局按键。
set -euo pipefail
test_bin=${1:-build/release/toneferry_desktop_local_playback_tests}
out=${2:-build/ux-thirteen/desktop}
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
    gawk '
        # en: A new picker may reuse an ID. Rebuild ownership for each parent assignment.
        # zh_CN: 新选择器可能复用编号，每次指定父窗口时重新关联归属。
        match($0, /get_xdg_surface\(new id (xdg_surface#[0-9]+), (wl_surface#[0-9]+)\)/, a) {
            surface[a[1]] = a[2]
            next
        }
        match($0, /(xdg_surface#[0-9]+)\.get_toplevel\(new id (xdg_toplevel#[0-9]+)\)/, a) {
            window[a[2]] = surface[a[1]]
            role[window[a[2]]] = "toplevel"
            next
        }
        match($0, /(xdg_toplevel#[0-9]+)\.set_parent\((xdg_toplevel#[0-9]+)\)/, a) {
            if (!(a[1] in window) || !(a[2] in window)) exit 1
            picker = window[a[1]]
            parent = window[a[2]]
            phase = "opened"
            ++opened
            role[window[a[1]]] = "picker"
            role[window[a[2]]] = "main"
            print $1, "picker", window[a[1]], "parent", window[a[2]]
            next
        }
        match($0, /(xdg_toplevel#[0-9]+)\.destroy\(/, a) {
            id = window[a[1]]
            if (id == picker && phase == "focused") phase = "closed"
            print $1, "destroy", id, role[id]
            delete role[id]
            delete window[a[1]]
            next
        }
        match($0, /wl_keyboard#[0-9]+\.(enter|leave)\([0-9]+, (wl_surface#[0-9]+|nil)/, a) {
            if (a[1] == "enter" && a[2] == picker && phase == "opened") phase = "focused"
            if (a[1] == "enter" && a[2] == parent && phase == "closed") {
                ++returns
                phase = "returned"
            }
            print $1, a[1], a[2], (a[2] in role ? role[a[2]] : "unknown")
            next
        }
        /^\[/ { next }
        /qWaitForWindowFocused|isSuggestionListOpen|hasFocus\(|isActiveWindow\(|rowCount\(|selected\(\)|popup->currentIndex|FAILED:|All tests passed|assertions:/ { print }
        END {
            print "picker_returns", returns + 0
            if (opened != 2 || returns != 2) exit 1
        }
    ' |
    tee "$run/focus.log"
for row in 1 0; do
    test -s "$run/search-selected-$row.png"
done
grep -q 'All tests passed' "$run/focus.log"
