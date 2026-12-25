"""DESKTOP-03/04/10/12/13: control the installed, signed desktop over a private user bus."""

import hashlib
import json
import os
from pathlib import Path
import re
import shutil
import subprocess
import sys
from tempfile import TemporaryDirectory
import time

from desktop_open import check, environment, owner_pid, wait_for


ROOT = "org.mpris.MediaPlayer2"
PLAYER = ROOT + ".Player"
DEST = ROOT + ".io.github.hui_livio.ToneFerry"
OBJECT = "/org/mpris/MediaPlayer2"
PROPS = "org.freedesktop.DBus.Properties"


def exercise(launcher, sample, root, observe=None):
    env = environment(root, True)
    first, second = root / "First song.flac", root / "Second.flac"
    for file in (first, second):
        shutil.copyfile(sample, file)

    report = os.getenv("TONEFERRY_CI_PLAYBACK_LIBRARIES")
    snapshots = {}

    def capture(phase):
        if not report:
            return
        # Only the test's own installed desktop process is sampled. Keep paths out of the evidence.
        process = Path(f"/proc/{primary.pid}")
        check((process / "exe").samefile(launcher), "unexpected player binary")
        maps = (process / "maps").read_text()
        libraries = {Path(path).name for path in re.findall(r" (/[^\n]+[.]so(?:[.][0-9]+)*)(?: \(deleted\))?$", maps, re.M)}
        snapshots[phase] = sorted(libraries)

    def call(method, *params, success=True):
        reply = subprocess.run(
            ["dbus-send", "--session", "--print-reply", "--dest=" + DEST, OBJECT, method, *params],
            env=env, capture_output=True, timeout=4)
        check((reply.returncode == 0) == success, f"unexpected reply for {method}: {reply.stderr!r}")
        return reply.stdout.decode()

    def get(prop):
        value = call(PROPS + ".Get", "string:" + PLAYER, "string:" + prop)
        check(str(root) not in value and "file:///" not in value, "metadata exposed a local path")
        return value.split("variant", 1)[1].strip()

    def expect(prop, expected):
        wait_for(primary, lambda: get(prop) == expected, f"{prop} = {expected}")

    def current(title):
        value = get("Metadata")
        if title not in value:
            return None
        match = re.search(r'/ToneFerry/QueueItem/[0-9a-f]{32}', value)
        return match[0] if match else None

    def play(method, *args, success=True):
        return call(PLAYER + "." + method, *args, success=success)

    with (root / "desktop.log").open("w+b") as log:
        primary = subprocess.Popen([launcher, first.as_uri(), second.as_uri()], env=env,
                                   stdout=log, stderr=subprocess.STDOUT)
        try:
            wait_for(primary, lambda: owner_pid(env) == primary.pid, "instance service")
            capture("startup")
            call(ROOT + ".Raise")
            first_id = wait_for(primary, lambda: current(first.name), "first queue item")
            expect("PlaybackStatus", 'string "Playing"')
            expect("CanSeek", "boolean true")
            check("int64 40000000" in get("Metadata"), "expected duration in microseconds")
            wait_for(primary, lambda: int(get("Position").split()[-1]) > 0, "position advances")
            capture("playing")
            play("Pause")
            expect("PlaybackStatus", 'string "Paused"')
            expect("CanSeek", "boolean true")
            play("SetPosition", "objpath:" + first_id, "int64:2000999")
            expect("Position", "int64 2000000")
            expect("CanSeek", "boolean true")
            play("Seek", "int64:-1")
            expect("Position", "int64 1999000")
            capture("paused_seek")
            expect("CanSeek", "boolean true")
            play("SetPosition", "objpath:" + first_id, "int64:40000001")
            check(get("Position") == "int64 1999000", "out-of-range absolute target applied")

            for key, value, expected in (("Volume", "double:0", "double 0"),
                                         ("Volume", "double:0.625", "double 0.625"),
                                         ("LoopStatus", "string:Track", 'string "Track"'),
                                         ("LoopStatus", "string:None", 'string "None"'),
                                         ("Shuffle", "boolean:true", "boolean true"),
                                         ("Shuffle", "boolean:false", "boolean false")):
                call(PROPS + ".Set", "string:" + PLAYER, "string:" + key, "variant:" + value)
                expect(key, expected)
            play("PlayPause")
            expect("PlaybackStatus", 'string "Playing"')
            expect("CanSeek", "boolean true")
            # A headset button sends the same command in both directions.
            wait_for(primary, lambda: int(get("Position").split()[-1]) > 1999000, "playing after paused seek")
            play("PlayPause")
            expect("PlaybackStatus", 'string "Paused"')
            if os.getenv("TONEFERRY_TEST_RAPID_TOGGLE") == "1":
                # T09-P2: reproduce the immediate second press without waiting for a stable clock.
                paused_at = int(get("Position").split()[-1])
            else:
                expect("CanSeek", "boolean true")

                def held_position():
                    position = int(get("Position").split()[-1])
                    time.sleep(0.25)
                    check(get("PlaybackStatus") == 'string "Paused"', "media key pause did not hold")
                    return position if int(get("Position").split()[-1]) == position else None

                paused_at = wait_for(primary, held_position, "stable paused position")
            check(current(first.name) == first_id, "media key pause changed the queue item")
            play("PlayPause")
            expect("PlaybackStatus", 'string "Playing"')
            wait_for(primary, lambda: int(get("Position").split()[-1]) > paused_at, "media key resumed playback")
            check(current(first.name) == first_id, "media key resume changed the queue item")
            expect("CanSeek", "boolean true")
            play("Seek", "int64:9223372036854775807")
            second_id = wait_for(primary, lambda: current(second.name), "relative seek selects next")
            capture("track_change")
            check(first_id != second_id, "queue IDs must differ")
            expect("CanSeek", "boolean true")
            play("SetPosition", "objpath:" + first_id, "int64:30000000")
            play("Seek", "int64:9223372036854775807")
            time.sleep(0.1)
            check(current(second.name) == second_id, "stale or out-of-range seek changed selection")
            check(int(get("Position").split()[-1]) < 30000000, "stale seek landed on new track")
            play("Previous")
            wait_for(primary, lambda: current(first.name) == first_id, "return to original queue entry")
            expect("CanSeek", "boolean true")
            play("Next")
            wait_for(primary, lambda: current(second.name) == second_id, "next queue entry")
            expect("CanSeek", "boolean true")
            # Optional installed-package soak. Keep the original session, queue and process.
            duration = int(os.getenv("TONEFERRY_TEST_SOAK_SECONDS", "0"))
            check(duration >= 0, "negative soak duration")
            if duration:
                if observe:
                    observe("start", primary, 0)
                started = time.monotonic()
                switches = 0
                while time.monotonic() - started < duration:
                    play("Previous" if switches % 2 == 0 else "Next")
                    switches += 1
                    title, item = (first.name, first_id) if switches % 2 else (second.name, second_id)
                    wait_for(primary, lambda: current(title) == item, "stable queue identity")
                    expect("PlaybackStatus", 'string "Playing"')
                    # Opening publishes Playing before the first clock. Exercise rapid
                    # pause/resume only after this item has actually advanced.
                    wait_for(primary, lambda: int(get("Position").split()[-1]) > 0, "new track progress")
                    if switches % 4 == 0:
                        play("Pause")
                        expect("PlaybackStatus", 'string "Paused"')
                        play("Play")
                        expect("PlaybackStatus", 'string "Playing"')
                    start = int(get("Position").split()[-1])
                    time.sleep(1.35)
                    check(int(get("Position").split()[-1]) > start, "stalled playback")
                    check(current(title) == item and owner_pid(env) == primary.pid, "item or instance changed")
                    if observe:
                        observe("progress", primary, switches)
                    else:
                        print(f"soak elapsed={time.monotonic() - started:.3f} switches={switches}", flush=True)
                if observe:
                    observe("end", primary, switches)
            play("Stop")
            expect("PlaybackStatus", 'string "Stopped"')
            capture("stopped")
            play("Play")
            expect("PlaybackStatus", 'string "Playing"')
            expect("CanSeek", "boolean true")
            play("OpenUri", "string:https://private.invalid/test.flac", success=False)
            play("OpenUri", "string:" + first.as_uri())
            # An odd number of switches leaves the first title visible until OpenUri completes.
            wait_for(primary, lambda: current(first.name) not in (None, first_id),
                     "OpenUri must select a new queue entry")
            call(ROOT + ".Quit")
            check(primary.wait(timeout=8) == 0, "Quit did not shut down cleanly")
            # B1 uses the same profile and installed launcher after a clean shutdown.
            primary = subprocess.Popen([launcher, second.as_uri()], env=env,
                                       stdout=log, stderr=subprocess.STDOUT)
            wait_for(primary, lambda: owner_pid(env) == primary.pid, "restarted instance service")
            wait_for(primary, lambda: current(second.name), "restarted file selection")
            expect("PlaybackStatus", 'string "Playing"')
            wait_for(primary, lambda: int(get("Position").split()[-1]) > 0, "playback after restart")
            capture("restart")
            call(ROOT + ".Quit")
            check(primary.wait(timeout=8) == 0, "restarted instance did not quit")
        finally:
            if primary.poll() is None:
                primary.kill()
                primary.wait()
            log.seek(0)
            text = log.read()
            check(str(root).encode() not in text and b"private.invalid" not in text, "log exposed path or URI")


    if report:
        path = Path(report)
        combined = sorted({name for phase in snapshots.values() for name in phase})
        path.write_text("\n".join(combined) + "\n")
        with launcher.open("rb") as stream:
            checksum = hashlib.file_digest(stream, "sha256").hexdigest()
        path.with_suffix(".json").write_text(json.dumps({"desktop_sha256": checksum, "phases": snapshots},
                                                       indent=2) + "\n")


if __name__ == "__main__":
    with TemporaryDirectory(prefix="toneferry-media-") as directory:
        exercise(Path(sys.argv[1]), Path(sys.argv[2]), Path(directory))
    print("Installed MPRIS controls passed")
