"""DESKTOP-03/04/10/12/13: control the installed, signed desktop over a private user bus."""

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


def exercise(launcher, sample, root):
    env = environment(root, True)
    first, second = root / "First song.flac", root / "Second.flac"
    for file in (first, second):
        shutil.copyfile(sample, file)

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
            call(ROOT + ".Raise")
            first_id = wait_for(primary, lambda: current(first.name), "first queue item")
            expect("PlaybackStatus", 'string "Playing"')
            expect("CanSeek", "boolean true")
            check("int64 40000000" in get("Metadata"), "expected duration in microseconds")
            wait_for(primary, lambda: int(get("Position").split()[-1]) > 0, "position advances")
            if report := os.getenv("TONEFERRY_CI_PLAYBACK_LIBRARIES"):
                # Report library basenames only, never the profile or media paths.
                maps = Path(f"/proc/{primary.pid}/maps").read_text()
                libraries = {Path(path).name for path in re.findall(r" (/[^\n]+[.]so(?:[.][0-9]+)*)$", maps, re.M)}
                Path(report).write_text("\n".join(sorted(libraries)) + "\n")
            play("Pause")
            expect("PlaybackStatus", 'string "Paused"')
            expect("CanSeek", "boolean true")
            play("SetPosition", "objpath:" + first_id, "int64:2000999")
            expect("Position", "int64 2000000")
            expect("CanSeek", "boolean true")
            play("Seek", "int64:-1")
            expect("Position", "int64 1999000")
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
            play("Seek", "int64:9223372036854775807")
            second_id = wait_for(primary, lambda: current(second.name), "relative seek selects next")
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
            play("Stop")
            expect("PlaybackStatus", 'string "Stopped"')
            play("Play")
            expect("PlaybackStatus", 'string "Playing"')
            expect("CanSeek", "boolean true")
            play("OpenUri", "string:https://private.invalid/test.flac", success=False)
            play("OpenUri", "string:" + first.as_uri())
            reopened = wait_for(primary, lambda: current(first.name), "repeated open")
            check(reopened != first_id, "OpenUri must select a new queue entry")
            call(ROOT + ".Quit")
            check(primary.wait(timeout=8) == 0, "Quit did not shut down cleanly")
            # B1 uses the same profile and installed launcher after a clean shutdown.
            primary = subprocess.Popen([launcher, second.as_uri()], env=env,
                                       stdout=log, stderr=subprocess.STDOUT)
            wait_for(primary, lambda: owner_pid(env) == primary.pid, "restarted instance service")
            wait_for(primary, lambda: current(second.name), "restarted file selection")
            expect("PlaybackStatus", 'string "Playing"')
            wait_for(primary, lambda: int(get("Position").split()[-1]) > 0, "playback after restart")
            call(ROOT + ".Quit")
            check(primary.wait(timeout=8) == 0, "restarted instance did not quit")
        finally:
            if primary.poll() is None:
                primary.kill()
                primary.wait()
            log.seek(0)
            text = log.read()
            check(str(root).encode() not in text and b"private.invalid" not in text, "log exposed path or URI")


if __name__ == "__main__":
    with TemporaryDirectory(prefix="toneferry-media-") as directory:
        exercise(Path(sys.argv[1]), Path(sys.argv[2]), Path(directory))
    print("Installed MPRIS controls passed")
