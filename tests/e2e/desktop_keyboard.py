"""Probe restored playback, keyboard focus and device feedback on the private Xvfb desktop."""

from contextlib import closing
import os
from pathlib import Path
import shutil
import sqlite3
import subprocess
from tempfile import TemporaryFile
import time

from arch_first_pcm import stop
from check_pipewire_route import check_desktop_stream, check_links, inventory, read_graph
from desktop_open import check
from desktop_output import DEFAULT, HEADPHONES, command, create_sink, key, reject_output_write, setting
from desktop_ui import Atspi, Desktop, children, run

TAB = 0xff09
BACKTAB = 0xfe20
SPACE = 0x20


def focused(node):
    return node.get_state_set().contains(Atspi.StateType.FOCUSED)


def traverse(target, symbol):
    # A bound allows additional stops without sending keys indefinitely in a focus loop.
    for count in range(32):
        if focused(target):
            return count
        key(symbol)
        time.sleep(0.08)
    check(focused(target), "could not reach " + target.get_name())
    return 32


def navigation(ui, chinese):
    home = ui.control("首页" if chinese else "Home", "check box")
    action = ui.control("继续上次" if chinese else "Continue last playback")
    search = ui.control("搜索本地音乐" if chinese else "Search local music", "text")
    devices = ui.control("打开音频设备设置" if chinese else "Open audio device settings")
    resume = ui.control("继续上次播放" if chinese else "Resume saved playback")
    ui.wait(lambda: focused(home), "initial Home focus")
    to_action = traverse(action, TAB)
    to_search = traverse(search, TAB)

    # A hidden proxy may emit a focus event while printable keys still go to the editor.
    check(not Atspi.Text.get_text(search, 0, -1), "search field was not empty")
    key(TAB)
    key(ord("q"))
    ui.wait(lambda: focused(devices) or Atspi.Text.get_text(search, 0, -1), "Tab destination or typed marker")
    text = Atspi.Text.get_text(search, 0, -1)
    forward = focused(devices) and not focused(search) and text == ""
    if forward:
        key(BACKTAB)
        ui.wait(lambda: focused(search), "backward to search")
    else:
        check(focused(search) and text == "q", "unexpected forward focus or text")
        key(0xff1b)  # Escape
        ui.wait(lambda: not Atspi.Text.get_text(search, 0, -1), "cleared focus probe")

    # Complete the independent reverse path even when the forward probe found a defect.
    reverse = traverse(resume, BACKTAB)
    return {"probe_entered_search": text == "q", "home_to_action": to_action, "action_to_search": to_search,
            "backtabs_to_resume": reverse, "checks": {"forward_tab": forward}}


def feedback(ui, combo, expected, resize):
    check(combo.grab_focus(), "output picker refused focus")
    ui.wait(lambda: focused(combo), "output picker focus")
    key(SPACE)
    ui.control("Headphones", "list item")
    key(0xff57)  # End
    key(0xff0d)  # Return
    ui.wait(lambda: focused(combo) and combo.get_description() == expected, "output feedback")
    label = ui.control(expected, "label")
    width = combo.get_size().x
    ui.press(resize)
    ui.wait(lambda: combo.get_size().x != width, "picker width changed")
    check(combo.get_description() == expected, "picker lost feedback on resize")
    return {"expected": expected, "after_resize": label.get_name()}


def save_fixed(ui, chinese, database, result):
    ui.press("打开音频设备设置" if chinese else "Open audio device settings")
    combo = ui.control("下次启动时的输出设备" if chinese else "Output on next start", "combo box")
    failed = "无法保存音频输出设置，请重试。" if chinese else "Could not save audio output. Try again."
    saved = "已保存音频输出设置，重启 ToneFerry 后生效。" if chinese else "Audio output saved. Restart ToneFerry to apply."
    with reject_output_write(database):
        result["rejected"] = feedback(ui, combo, failed, "最大化" if chinese else "Maximize")
        check(setting(database) is None, "failed save changed the selection")
    result["saved"] = feedback(ui, combo, saved, "还原" if chinese else "Restore")
    for name in ("rejected", "saved"):
        result["checks"][name + "_label"] = result[name]["after_resize"] == result[name]["expected"]
    check(setting(database) == ({"mode": "fixed", "deviceId": HEADPHONES, "displayName": "Headphones"}, 1),
          "fixed output not saved")


def reconnect(stack, chinese, phones, item, output, result):
    log = stack.enter_context(TemporaryFile(mode="w+t"))
    monitor = subprocess.Popen(["stdbuf", "-oL", "pw-link", "-lm"], stdout=log)
    stack.callback(stop, monitor)
    mark = output.signals
    ui = Desktop(stack)
    ui.expect("PlaybackStatus", "Paused")
    traverse(ui.control("继续上次" if chinese else "Continue last playback"), TAB)
    key(SPACE)
    ui.expect("PlaybackStatus", "Playing")
    ui.press("打开音频设备设置" if chinese else "Open audio device settings")
    ui.control("当前输出设备：Headphones" if chinese else "Current output: Headphones", "label")
    check_desktop_stream(read_graph(), ui.process.pid, HEADPHONES, True)
    command("pw-cli", "destroy", str(phones["id"]))
    ui.expect("PlaybackStatus", "Paused")
    details = ui.control("音频已中断，请检查固定设备。" if chinese else "Audio interrupted. Check the fixed device.", "label")
    button = ui.control("继续播放" if chinese else "Continue")
    prompt, = [node.get_name() for node in children(details.get_parent())
               if node.get_role_name() == "label" and node.get_name().startswith("请重新连接" if chinese else "Reconnect")]
    result.update(prompt=prompt, button=button.get_name())
    result["checks"]["reconnect_prompt"] = button.get_name().casefold() in prompt.casefold()
    interrupted = ui.get("Position")
    create_sink()
    replacement = ui.wait(lambda: inventory()[0].get(HEADPHONES), "replacement headphones")
    check(phones["instance"] != replacement["instance"], "missing replacement")
    result["backtabs_to_continue"] = traverse(button, BACKTAB)
    check(ui.get("PlaybackStatus") == "Paused" and ui.get("Position") == interrupted and not inventory()[1],
          "unexpected activity before explicit continue")
    key(SPACE)
    ui.expect("PlaybackStatus", "Playing")
    ui.wait(lambda: ui.get("Position") > interrupted + 400_000, "continued after reconnect")
    check(ui.track(item), "reconnection changed tracks")
    check_desktop_stream(read_graph(), ui.process.pid, HEADPHONES, True)
    ui.quit()
    output.silent(mark)
    check(monitor.poll() is None, "link monitor exited")
    stop(monitor)
    check(check_links(log, HEADPHONES) == 4, "expected only two stereo connections")


def exercise(stack, language, database, output):
    chinese = language == "zh_CN"
    if chinese:
        os.environ.update(LANG="zh_CN.UTF-8", LANGUAGE="zh_CN")
    socket = Path(os.environ["TONEFERRY_TEST_PIPEWIRE_SOCKET"])
    check(socket.is_socket() and socket == Path(os.environ["PIPEWIRE_RUNTIME_DIR"]) / os.environ["PIPEWIRE_REMOTE"],
          "expected private PipeWire socket")
    sinks, links, defaults = inventory()
    check(set(sinks) == {DEFAULT} and not links and defaults == [DEFAULT], "expected a private virtual output")
    command("wpctl", "set-default", str(sinks[DEFAULT]["id"]))
    file = Path.cwd() / "Active.flac"
    shutil.copyfile("/mnt/tone.flac", file)
    ui = Desktop(stack, file)
    ui.expect("PlaybackStatus", "Playing")
    ui.wait(lambda: ui.get("Position") > 700_000 and output.signals, "initial PCM and progress")
    ui.quit()
    with closing(sqlite3.connect(database.as_uri() + "?mode=ro", uri=True)) as db:
        item, position = db.execute(
            "SELECT item_id,position_ms FROM queue_resume_checkpoint WHERE queue_id='local'").fetchone()
    check(position > 0, "missing playback checkpoint")

    mark = output.signals
    ui = Desktop(stack)
    ui.expect("PlaybackStatus", "Paused")
    result = navigation(ui, chinese)
    output.silent(mark)
    check(ui.get("PlaybackStatus") == "Paused" and ui.track(item) and ui.get("Position") == position * 1000,
          "navigation changed saved playback")
    key(SPACE)
    ui.expect("PlaybackStatus", "Playing")
    ui.wait(lambda: ui.get("Position") > position * 1000 + 400_000 and output.signals > mark, "resumed PCM")
    check(ui.track(item), "resumed a different item")
    result["resume_ms"] = position
    create_sink()
    phones = ui.wait(lambda: inventory()[0].get(HEADPHONES), "virtual headphones")
    save_fixed(ui, chinese, database, result)
    ui.quit()
    reconnect(stack, chinese, phones, item, output, result)
    return result


if __name__ == "__main__":
    run(exercise)
