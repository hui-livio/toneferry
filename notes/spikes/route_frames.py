"""Filter a single UI-14 test process's Wayland trace. Never store raw protocol traffic."""

import re
import sys
import time

# en: Use pipe receipt times on Linux's monotonic clock. The callback argument has
# an undefined epoch and the debug prefix may be a wall clock that wraps at midnight.
# zh_CN: 按 Linux 单调时钟记录管道读取时刻。回调参数的时间原点未定义，
# 调试前缀还可能使用午夜回绕的墙钟。
surfaces = {}
pending = {}
surface = None
callbacks = []
routes = set()
advertised = False
feedback = 0
for line in sys.stdin:
    now = time.monotonic_ns()
    if match := re.search(r"get_xdg_surface\(new id xdg_surface[#@](\d+), wl_surface[#@](\d+)\)", line):
        surfaces[match[1]] = match[2]
    elif match := re.search(r"xdg_surface[#@](\d+)\.get_toplevel\(", line):
        if surface is not None:
            sys.exit("Ambiguous UI-14 toplevel")
        surface = surfaces[match[1]]
    elif match := re.search(r"wl_surface[#@](\d+)\.frame\(new id wl_callback[#@](\d+)\)", line):
        if match[1] == surface:
            pending[match[2]] = now
    elif match := re.search(r"wl_callback[#@](\d+)\.done\(", line):
        if match[1] in pending:
            requested = pending.pop(match[1])
            callbacks.append((requested, now))
    elif '"wp_presentation"' in line and '.global(' in line:
        advertised = True
    elif re.search(r"wp_presentation[#@]\d+\.feedback\(", line):
        feedback += 1
    elif line.startswith("route width="):
        print(line.rstrip())
        data = dict(re.findall(r"(\w+)=(\d+)", line))
        start = int(data["start_mono_ms"]) * 1_000_000
        end = start + int(data["finished_ns"])
        # en: Exclude the first millisecond because Qt truncates the reference timestamp.
        # zh_CN: Qt 截断参考时间戳，排除首毫秒的边界歧义。
        offsets = [stamp - start for request, stamp in callbacks if start + 1_000_000 <= request <= stamp <= end]
        if not offsets or surface is None:
            sys.exit("No matching toplevel frame callback observed during UI-14")
        print(f"surface={surface} callbacks={len(offsets)} received_offset_ns={offsets}")
        routes.add((int(data["width"]), int(data["theme"])))
        surface = None
        pending.clear()
        callbacks.clear()
    elif line.startswith("All tests passed") or ": FAILED:" in line:
        print(line.rstrip())

print(f"wp_presentation_advertised={advertised} feedback_requests={feedback}")
if routes != {(width, theme) for width in (960, 1280) for theme in (1, 2, 3)}:
    sys.exit("Incomplete UI-14 route matrix")
