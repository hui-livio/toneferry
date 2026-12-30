"""Exercise LINUX-01 using only the installed settings page and two isolated PipeWire sinks."""

from contextlib import closing, contextmanager, ExitStack
from io import StringIO
import json
import os
from pathlib import Path
import shutil
import sqlite3
import subprocess
import sys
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


def select(ui, previous, choice=None, feedback=None, *, choices=(FOLLOW, DEFAULT, FIXED)):
    combo = ui.control("Output on next start", "combo box")
    check(combo.grab_focus(), "cannot focus output picker")

    def picker_focus():
        return combo.get_state_set().contains(Atspi.StateType.FOCUSED)

    ui.wait(picker_focus, "picker focus")
    key(0x20)  # Space
    options = ui.control("Options", "list")
    names = [item.get_name() for item in children(options)]
    check(sorted(names) == sorted(choices), "unexpected output choices")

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


@contextmanager
def reject_output_write(database):
    # Only the throwaway profile is writable. Exercise a rejected write without changing any setting.
    with closing(sqlite3.connect(database)) as db:
        db.execute("""CREATE TRIGGER reject_output BEFORE INSERT ON settings
                      WHEN NEW.key='device.output' BEGIN SELECT RAISE(ABORT,'test rejection'); END""")
        try:
            yield
        finally:
            db.execute("DROP TRIGGER reject_output")


def save(ui, database, previous, choice, retry):
    before = setting(database)
    select(ui, previous, choice)
    check(setting(database) == before, "cancel changed saved output")
    target = DEFAULT if previous == FOLLOW else HEADPHONES
    ui.control("Current output: " + (DEFAULT if previous == FOLLOW else FIXED), "label")
    if retry:
        with reject_output_write(database):
            select(ui, previous, choice, FAILED)
            check(setting(database) == before, "failed save changed output")
            check_desktop_stream(read_graph(), ui.process.pid, target, previous == FIXED)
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


def restart(stack, database, output, track, saved, choice, *, preserved=None):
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
    if preserved is not None:
        check(profile(database)[1] == preserved, "restart changed playback data before explicit resume")
        ui.control("Remove current track from favorites", "check box")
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


def profile(database):
    # A dict would discard duplicate JSON keys. Keep the exact stored text and all playback
    # records in one read transaction so a rejected file open cannot silently alter the library.
    with closing(sqlite3.connect(database.as_uri() + "?mode=ro", uri=True)) as db:
        db.execute("BEGIN")
        check(not db.execute("PRAGMA foreign_key_check").fetchall(), "broken profile references")
        device = db.execute("SELECT value_json, revision, updated_at FROM settings WHERE key='device.output'").fetchone()
        tables = ("queue_state", "queue_items", "queue_resume_checkpoint", "favorites",
                  "tracks", "track_sources", "play_history")
        playback = {table: db.execute(f"SELECT * FROM {table} ORDER BY 1").fetchall() for table in tables}
        return device, playback


def link_count(log):
    # Reading through the shared file offset would redirect the running monitor's next write.
    fd = log.fileno()
    return check_links(StringIO(os.pread(fd, os.fstat(fd).st_size, 0).decode()), DEFAULT)


def reset_failed_output(stack, files, database, output, sinks, *, invalid):
    # Both sinks are live. A missing ID shares a display name with a valid sink. The corrupt
    # record references the live headphones, so accepting either mode would open a real route.
    if invalid:
        record = ('{"mode":"fixed","mode":"followSystemDefault",'
                  '"deviceId":"toneferry_headphones","displayName":"Headphones"}')
        error = "StorageFailure"
        selected = "Invalid output setting"
        choices = [FOLLOW, selected]
        guidance = "Select Follow system default to reset the invalid output setting."
    else:
        record = '{"mode":"fixed","deviceId":"missing","displayName":"Headphones"}'
        error = "AudioDeviceUnavailable"
        selected = "Fixed device unavailable"
        choices = [FOLLOW, DEFAULT, FIXED, selected]
        guidance = "Fixed device unavailable. Reconnect or select another output and restart ToneFerry."
    with closing(sqlite3.connect(database)) as db:
        db.execute("INSERT INTO settings(key,value_json,revision,updated_at) VALUES('device.output',?,42,1)", (record,))
        db.commit()
    device, preserved = profile(database)
    check(device == (record, 42, 1) and len(preserved["queue_items"]) == 2 and len(preserved["favorites"]) == 1
          and len(preserved["queue_resume_checkpoint"]) == 1, "incomplete initial profile")

    mark = output.signals
    diagnostics = stack.enter_context(TemporaryFile(mode="w+t"))

    # Replay the failing process's log even if a UI assertion stops the test before normal exit.
    def replay():
        diagnostics.seek(0)
        shutil.copyfileobj(diagnostics, sys.stderr)

    stack.callback(replay)
    ui = Desktop(stack, *files, stderr=diagnostics)
    ui.press("Open audio device settings")
    ui.control(guidance, "label")

    def stopped(duration=0):
        deadline = time.monotonic() + duration
        while True:
            check(ui.get("PlaybackStatus") == "Stopped" and ui.get("Position") == 0, "unexpected playback")
            check(inventory() == (sinks, [], [DEFAULT]), "unexpected fallback")
            output.silent(mark)
            if time.monotonic() >= deadline:
                return
            time.sleep(0.05)

    stopped(0.6)
    check(profile(database) == (device, preserved), "startup changed profile")
    select(ui, selected, FOLLOW, choices=choices)
    check(profile(database) == (device, preserved), "cancel changed profile")
    with reject_output_write(database):
        select(ui, selected, FOLLOW, FAILED, choices=choices)
        check(profile(database) == (device, preserved), "failed reset changed profile")
        stopped()
    select(ui, selected, FOLLOW, SAVED, choices=choices)
    select(ui, FOLLOW)
    stopped(1.2)
    reset, current = profile(database)
    check(current == preserved, "reset changed playback data")
    check(reset and reset[1] == 43, "reset did not increment revision once")
    check(json.loads(reset[0], object_pairs_hook=list) == [("mode", "followSystemDefault")],
          "reset did not commit exactly one unambiguous mode")
    saved = json.loads(reset[0]), reset[1]
    ui.quit(expected_exit=1)
    diagnostics.seek(0)
    events = [json.loads(line) for line in diagnostics if line.startswith("{")]
    codes = [(event["operation"], event["resultCode"]) for event in events]
    check(codes == [("host.start", error), ("host.shutdown", "Ok")], f"unexpected host results {codes}")
    check(profile(database) == (reset, preserved), "shutdown changed recovered profile")
    output.silent(mark)
    return codes[0][1], saved, preserved


def recovery(stack, mode, database, output, speaker, file):
    problem = mode.removesuffix("_with_file")
    check(problem in ("missing_device", "duplicate_mode"), "unknown recovery case")
    tail = file.with_name("Tail.flac")
    shutil.copyfile(file, tail)
    files = []
    if mode != problem:
        other = file.with_name("Other.flac")
        shutil.copyfile(file, other)
        files.append(other)

    # Capture known stereo playback before and after the failure to detect a dead link monitor.
    log = stack.enter_context(TemporaryFile(mode="w+t"))
    monitor = subprocess.Popen(["stdbuf", "-oL", "pw-link", "-lm"], stdout=log)
    stack.callback(stop, monitor)
    ui = Desktop(stack, file, tail)
    ui.expect("PlaybackStatus", "Playing")
    ui.press("Add current track to favorites", "check box")
    ui.control("Remove current track from favorites", "check box")
    ui.press("Open audio device settings")
    track = ui.get("Metadata")["mpris:trackid"]
    phones = ui.wait(lambda: inventory()[0].get(HEADPHONES), "headphones")
    playing(ui, track, speaker, phones, False, 0)
    check(output.signals > 0, "no initial signal")
    ui.quit()
    check(link_count(log) == 2, "missing initial stereo links")
    mark = output.signals
    sinks = {DEFAULT: speaker, HEADPHONES: phones}
    with ExitStack() as failed_session:
        error, saved, preserved = reset_failed_output(
            failed_session, files, database, output, sinks, invalid=problem == "duplicate_mode")
    check(link_count(log) == 2, "unexpected link during startup failure or reset")
    output.silent(mark)

    ui, position = restart(stack, database, output, track, saved, FOLLOW, preserved=preserved)
    playing(ui, track, speaker, phones, False, position)
    check(output.signals > mark, "no signal after explicit resume")
    ui.quit()
    check(monitor.poll() is None, "link monitor exited")
    stop(monitor)
    additions = check_links(log, DEFAULT)
    check(additions == 4, "expected only initial and recovered stereo streams")
    return {"startup_error": error, "reset_revision": saved[1], "resume_ms": position // 1000,
            "queue_items": len(preserved["queue_items"]), "favorites": len(preserved["favorites"]),
            "default_link_additions": additions, "default_pcm_restored": True, "listening_confirmed": None}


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
    if mode not in ("fixed", "retry"):
        return recovery(stack, mode, database, output, speaker, file)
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
