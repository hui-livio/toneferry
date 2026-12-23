"""Run with a private D-Bus session. Drop only this player's WSLg connection during silent playback."""
import os
from pathlib import Path
import select
import socket
import subprocess
import sys
import tempfile
import threading
import time

from desktop_media import DEST, OBJECT, PLAYER, PROPS, ROOT
from desktop_open import check, environment, owner_pid, wait_for


def relay(listener, stop):
    listener.settimeout(10)
    client, _ = listener.accept()
    with client, socket.socket(socket.AF_UNIX) as output:
        output.connect("/mnt/wslg/PulseServer")
        while not stop.is_set():
            for source in select.select([client, output], [], [], 0.05)[0]:
                data = source.recv(65536)
                if not data:
                    return
                (output if source is client else client).sendall(data)


def exercise(binary, folder):
    env = environment(folder, False)
    env.pop("QT_AUDIO_BACKEND")
    conf = folder / "client.conf"
    conf.write_text("enable-shm = no\nenable-memfd = no\n")
    env.update(PULSE_SERVER="unix:/mnt/wslg/PulseServer", PULSE_CLIENTCONFIG=str(conf))
    sample = folder / "silent.flac"
    subprocess.run(["ffmpeg", "-v", "error", "-f", "lavfi", "-i", "anullsrc=r=44100:cl=stereo",
                    "-t", "40", "-sample_fmt", "s16", sample], check=True, timeout=15)

    def call(*args):
        return subprocess.check_output(["dbus-send", "--session", "--print-reply", "--dest=" + DEST, OBJECT,
                                        *args], env=env, text=True, timeout=4)

    def get(prop):
        return call(PROPS + ".Get", "string:" + PLAYER, "string:" + prop).split("variant")[-1].strip()

    def position_us():
        return int(get("Position").split()[-1])

    # A private mount replaces the WSLg endpoint only inside the test process.
    cmd = ["bwrap", "--die-with-parent", "--ro-bind", "/", "/", "--dev", "/dev", "--bind", folder, folder,
           "--bind", folder, "/mnt/wslg", "--", binary, sample]
    with socket.socket(socket.AF_UNIX) as listener:
        listener.bind(str(folder / "PulseServer"))
        listener.listen(1)
        stop = threading.Event()
        thread = threading.Thread(target=relay, args=(listener, stop), daemon=True)
        thread.start()
        with subprocess.Popen(cmd, env=env, cwd=folder) as app:
            try:
                wait_for(app, lambda: owner_pid(env), "private bus")
                wait_for(app, lambda: get("PlaybackStatus") == 'string "Playing"', "WSLg playback")
                # A stalled RDP sink can accept the first buffer and still report Playing.
                previous = wait_for(app, position_us, "media consumption")
                for _ in range(3):
                    time.sleep(2)
                    current = position_us()
                    check(current - previous >= 1_500_000,
                          f"WSLg playback advanced only {current - previous} us in two seconds")
                    previous = current
                stop.set()
                thread.join(3)
                check(not thread.is_alive(), "WSLg relay did not disconnect")
                wait_for(app, lambda: get("PlaybackStatus") == 'string "Stopped"', "device loss")
                call(ROOT + ".Quit")
                check(app.wait(timeout=6) == 0, "shutdown after device loss")
            finally:
                stop.set()
                if app.poll() is None:
                    app.kill()


if __name__ == "__main__":
    if os.environ.get("TONEFERRY_WSLG_TEST_BUS") != str(os.getppid()):
        os.execvpe("dbus-run-session", ["dbus-run-session", "--", sys.executable, "-B", *sys.argv],
                   dict(os.environ, TONEFERRY_WSLG_TEST_BUS=str(os.getpid())))
    with tempfile.TemporaryDirectory() as directory:
        exercise(Path(sys.argv[1]).resolve(strict=True), Path(directory))
    print("WSLg playback, disconnect and shutdown passed")
