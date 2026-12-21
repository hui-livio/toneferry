"""Capture a long title on the installed desktop using the CI audio fixture."""

import os
from pathlib import Path
import shutil
import subprocess
import sys
import time


def get(name):
    reply = subprocess.check_output([
        "dbus-send", "--session", "--print-reply",
        "--dest=org.mpris.MediaPlayer2.io.github.hui_livio.ToneFerry",
        "/org/mpris/MediaPlayer2", "org.freedesktop.DBus.Properties.Get",
        "string:org.mpris.MediaPlayer2.Player", "string:" + name,
    ], text=True, timeout=2, stderr=subprocess.PIPE)
    return reply.split("variant", 1)[1].strip()


def capture(app):
    song = Path.cwd() / ("ToneFerry narrow window playback with a long local title " * 2 + "01.flac")
    shutil.copyfile(Path(__file__).resolve().parents[2] / "tests/fixtures/keyboard_seek.flac", song)
    with subprocess.Popen([app, song.as_uri()]) as player:
        try:
            deadline = time.monotonic() + 8
            while time.monotonic() < deadline and player.poll() is None:
                try:
                    if song.name in get("Metadata") and get("PlaybackStatus") == 'string "Playing"':
                        start = int(get("Position").split()[-1])
                        if start > 0:
                            break
                except subprocess.CalledProcessError:
                    # The private MPRIS service is registered asynchronously.
                    pass
                time.sleep(0.1)
            else:
                raise RuntimeError("Long title did not begin playback")
            time.sleep(0.5)
            end = int(get("Position").split()[-1])
            if not 0 < start < end or get("PlaybackStatus") != 'string "Playing"':
                raise RuntimeError("Playback did not advance")
            print(f"Playing {start} -> {end} us")
        finally:
            player.terminate()
            try:
                player.wait(timeout=2)
            except subprocess.TimeoutExpired:
                player.kill()


if __name__ == "__main__":
    if not Path(os.environ["PIPEWIRE_REMOTE"]).is_socket():
        raise SystemExit("Use scripts/with_ci_audio.sh")
    capture(sys.argv[1])
