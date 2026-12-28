"""Exercise LINUX-01 using only the installed settings page and two isolated PipeWire sinks."""

from contextlib import closing
import json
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
from desktop_ui import Atspi, Desktop, children, run

DEFAULT = "toneferry_ci"
HEADPHONES = "toneferry_headphones"
FOLLOW = "Follow system default"
FIXED = "Headphones"
FAILED = "Could not save audio output. Try again."
SAVED = "Audio output saved. Restart ToneFerry to apply."


def command(*args):
    subprocess.run(args, check=True, timeout=5, stdout=subprocess.DEVNULL)


def create_sink():
    command("pw-cli", "create-node", "adapter",
            "{ factory.name = support.null-audio-sink node.name = toneferry_headphones "
            "node.description = Headphones media.class = Audio/Sink audio.position = [ FL FR ] "
            "object.linger = true priority.session = 1 }")


def setting(database):
    with closing(sqlite3.connect(database.as_uri() + "?mode=ro", uri=True, timeout=1)) as db:
        row = db.execute("SELECT value_json,revision FROM settings WHERE key='device.output'").fetchone()
        return (json.loads(row[0]), row[1]) if row else None


def key(symbol):
    check(Atspi.generate_keyboard_event(symbol, None, Atspi.KeySynthType.SYM), "key event failed")


def select(ui, previous, choice=None, feedback=None):
    combo = ui.control("Output on next start", "combo box")
    check(combo.grab_focus(), "cannot focus output picker")

    def picker_focus():
        return combo.get_state_set().contains(Atspi.StateType.FOCUSED)

    ui.wait(picker_focus, "picker focus")
    key(0x20)  # Space
    options = ui.control("Options", "list")
    names = [item.get_name() for item in children(options)]
    check(sorted(names) == sorted([FOLLOW, DEFAULT, FIXED]), "unexpected output choices")

    def focused():
        return [item.get_name() for item in children(options)
                if item.get_state_set().contains(Atspi.StateType.FOCUSED)]

    ui.wait(lambda: focused() == [previous], "previous output " + previous)
    if choice:
        delta = names.index(choice) - names.index(previous)
        for _ in range(abs(delta)):
            key(0xff54 if delta > 0 else 0xff52)  # Down or Up
        ui.wait(lambda: focused() == [choice], "highlighted output " + choice)
    if feedback:
        key(0xff0d)  # Return
        ui.control(feedback, "label")
        ui.wait(lambda: combo.get_description() == feedback, "picker save feedback")
    else:
        key(0xff1b)  # Escape
    ui.wait(picker_focus, "focus returned to picker")


def save(ui, database, previous, choice, retry):
    before = setting(database)
    select(ui, previous, choice)
    check(setting(database) == before, "cancel changed saved output")
    target = DEFAULT if previous == FOLLOW else HEADPHONES
    ui.control("Current output: " + (DEFAULT if previous == FOLLOW else FIXED), "label")
    if retry:
        # Only the throwaway profile is writable. Exercise a rejected write without changing any setting.
        with closing(sqlite3.connect(database)) as db:
            db.execute("""CREATE TRIGGER reject_output BEFORE INSERT ON settings
                          WHEN NEW.key='device.output' BEGIN SELECT RAISE(ABORT,'test rejection'); END""")
            try:
                select(ui, previous, choice, FAILED)
                check(setting(database) == before, "failed save changed output")
                check_desktop_stream(read_graph(), ui.process.pid, target, previous == FIXED)
            finally:
                db.execute("DROP TRIGGER reject_output")
    select(ui, previous, choice, SAVED)
    select(ui, choice)
    expected = ({"mode": "fixed", "deviceId": HEADPHONES, "displayName": FIXED}
                if choice == FIXED else {"mode": "followSystemDefault"})
    saved = setting(database)
    check(saved == (expected, before[1] + 1 if before else 1), "wrong output or revision")
    return saved


def playing(ui, track, speaker, headphones, fixed, start):
    target = HEADPHONES if fixed else DEFAULT
    ui.expect("PlaybackStatus", "Playing")
    ui.control("Current output: " + (FIXED if fixed else DEFAULT), "label")
    ui.control("Output policy: " + ("Fixed device" if fixed else FOLLOW), "label")
    ui.wait(lambda: ui.get("Position") > start + 300_000, "playback progress")
    check(ui.get("Metadata")["mpris:trackid"] == track, "track changed")
    graph = read_graph()
    sinks, _, defaults = inventory(graph)
    check(sinks == {DEFAULT: speaker, HEADPHONES: headphones} and defaults == [DEFAULT], "sink change")
    return check_desktop_stream(graph, ui.process.pid, target, fixed)


def restart(stack, database, output, track, saved, choice):
    with closing(sqlite3.connect(database.as_uri() + "?mode=ro", uri=True)) as db:
        checkpoint = db.execute("""
            SELECT item_id, position_ms FROM queue_resume_checkpoint WHERE queue_id='local'
        """).fetchone()
    check(checkpoint and checkpoint[1] > 0, "missing committed position")
    mark = output.signals
    ui = Desktop(stack)
    ui.expect("PlaybackStatus", "Paused")
    position = checkpoint[1] * 1000
    ui.press("Open audio device settings")
    select(ui, choice)
    check(ui.track(checkpoint[0]) and ui.get("Position") == position and ui.get("PlaybackStatus") == "Paused"
          and ui.get("Metadata")["mpris:trackid"] == track, "restart lost paused playback")
    check(setting(database) == saved, "restart changed saved output")
    output.silent(mark)
    ui.press("Resume saved playback")
    return ui, position


def paused(ui, output, mark, track, position, sinks, duration):
    deadline = time.monotonic() + duration
    while True:
        check(inventory() == (sinks, [], [DEFAULT]), "unexpected route during interruption")
        check(ui.get("PlaybackStatus") == "Paused" and ui.get("Position") == position
              and ui.get("Metadata")["mpris:trackid"] == track, "interrupted playback changed")
        output.silent(mark)
        if time.monotonic() >= deadline:
            return
        time.sleep(0.05)


def exercise(stack, mode, database, output):
    socket = Path(os.environ["TONEFERRY_TEST_PIPEWIRE_SOCKET"])
    check(socket.is_socket() and socket == Path(os.environ["PIPEWIRE_RUNTIME_DIR"]) / os.environ["PIPEWIRE_REMOTE"],
          "expected private PipeWire socket")
    sinks, targets, defaults = inventory()
    check(set(sinks) == {DEFAULT} and not targets and defaults == [DEFAULT], "expected a private default")
    speaker = sinks[DEFAULT]
    command("wpctl", "set-default", str(speaker["id"]))
    create_sink()
    file = Path.cwd() / "Output.flac"
    shutil.copyfile("/mnt/tone.flac", file)
    ui = Desktop(stack, file)
    ui.expect("PlaybackStatus", "Playing")
    ui.press("Open audio device settings")
    ui.control("Current output: toneferry_ci", "label")
    track = ui.get("Metadata")["mpris:trackid"]
    original = ui.wait(lambda: inventory()[0].get(HEADPHONES), "headphones")
    check(setting(database) is None, "unexpected initial output setting")
    fixed = save(ui, database, FOLLOW, FIXED, mode == "retry")
    start, mark = ui.get("Position"), output.signals
    playing(ui, track, speaker, original, False, start)
    check(output.signals > mark, "saving a preference interrupted default playback")
    ui.quit()

    # Monitor the entire fixed session, including links that disappear between graph snapshots.
    log = stack.enter_context(TemporaryFile(mode="w+t"))
    monitor = subprocess.Popen(["stdbuf", "-oL", "pw-link", "-lm"], stdout=log)
    stack.callback(stop, monitor)
    mark = output.signals
    ui, fixed_position = restart(stack, database, output, track, fixed, FIXED)
    first_stream = playing(ui, track, speaker, original, True, fixed_position)
    command("pw-cli", "destroy", str(original["id"]))
    ui.expect("PlaybackStatus", "Paused")
    ui.control("Audio interrupted. Check the fixed device.", "label")
    ui.control("Reconnect the fixed device and press Play.", "label")
    interrupted = ui.get("Position")
    paused(ui, output, mark, track, interrupted, {DEFAULT: speaker}, 0.6)
    create_sink()
    replacement = ui.wait(lambda: inventory()[0].get(HEADPHONES), "replacement headphones")
    check(replacement["instance"] != original["instance"], "missing node replacement")
    paused(ui, output, mark, track, interrupted, {DEFAULT: speaker, HEADPHONES: replacement}, 1.2)
    ui.press("Continue")
    second_stream = playing(ui, track, speaker, replacement, True, interrupted)
    check(first_stream != second_stream, "stale stream on reconnect")
    check(setting(database) == fixed, "disconnect changed saved output")
    follow = save(ui, database, FIXED, FOLLOW, mode == "retry")
    playing(ui, track, speaker, replacement, True, ui.get("Position"))
    ui.quit()
    check(monitor.poll() is None, "link monitor exited")
    stop(monitor)
    additions = check_links(log, HEADPHONES)
    check(additions == 4, "expected just two stereo connections")
    output.silent(mark)

    ui, follow_position = restart(stack, database, output, track, follow, FOLLOW)
    playing(ui, track, speaker, replacement, False, follow_position)
    check(output.signals > mark, "default PCM did not return")
    ui.quit()
    return {"fixed_revision": fixed[1], "follow_revision": follow[1], "rejected_writes": 2 if mode == "retry" else 0,
            "fixed_sink_instances": [original["instance"], replacement["instance"]],
            "fixed_stream_instances": [first_stream, second_stream], "fixed_link_additions": additions,
            "fixed_resume_ms": fixed_position // 1000, "interrupted_ms": interrupted // 1000,
            "follow_resume_ms": follow_position // 1000, "default_pcm_restored": True, "listening_confirmed": None}


if __name__ == "__main__":
    run(exercise)
