"""DESKTOP-02/05/08/14: exercise the installed launcher on a private session bus."""

import argparse
from contextlib import closing, contextmanager
import ctypes
import fcntl
import os
from pathlib import Path
import select
import shutil
import sqlite3
import subprocess
import sys
from tempfile import TemporaryDirectory
import time
from urllib.parse import quote


SERVICE = "io.github.hui_livio.ToneFerry.Application"
NO_BUS = "unix:path=/dev/null"


def check(ok, reason):
    if not ok:
        raise AssertionError(reason)


def environment(root, playback):
    env = {
        "PATH": os.defpath, "LANG": "C.UTF-8",
        "DBUS_SESSION_BUS_ADDRESS": os.environ["DBUS_SESSION_BUS_ADDRESS"],
        "QT_QPA_PLATFORM": "offscreen", "QT_STYLE_OVERRIDE": "Fusion",
        "QT_AUDIO_BACKEND": "pulseaudio", "PULSE_SERVER": "unix:/dev/null",
    }
    for key in ("HOME", "TMPDIR", "XDG_RUNTIME_DIR", "XDG_DATA_HOME",
                "XDG_CONFIG_HOME", "XDG_STATE_HOME", "XDG_CACHE_HOME"):
        folder = root / key
        folder.mkdir(mode=0o700)
        env[key] = str(folder)
    if playback:
        socket = Path(os.environ.get("TONEFERRY_TEST_PIPEWIRE_SOCKET", ""))
        check(socket.is_absolute() and socket.is_socket(), "Set TONEFERRY_TEST_PIPEWIRE_SOCKET to an isolated socket")
        env.update(QT_AUDIO_BACKEND="pipewire", PIPEWIRE_RUNTIME_DIR=str(socket.parent),
                   PIPEWIRE_REMOTE=socket.name, TONEFERRY_TEST_PIPEWIRE_SOCKET=str(socket))
    return env


def owner_pid(env):
    response = subprocess.run(
        ["dbus-send", "--session", "--print-reply=literal", "--dest=org.freedesktop.DBus",
         "/org/freedesktop/DBus", "org.freedesktop.DBus.GetConnectionUnixProcessID", "string:" + SERVICE],
        capture_output=True, env=env, timeout=2)
    return int(response.stdout.split()[-1]) if response.returncode == 0 else None


def wait_for(primary, probe, reason):
    deadline = time.monotonic() + 8
    while time.monotonic() < deadline:
        check(primary.poll() is None, "primary exited before " + reason)
        result = probe()
        if result:
            return result
        time.sleep(0.025)
    raise AssertionError("timed out waiting for " + reason)


def check_lock(stream, held):
    try:
        fcntl.flock(stream, fcntl.LOCK_EX | fcntl.LOCK_NB)
    except BlockingIOError:
        check(held, "lock remained held after exit")
    else:
        fcntl.flock(stream, fcntl.LOCK_UN)
        check(not held, "primary did not keep the lock")


@contextmanager
def no_new_connections(database):
    # Even a short-lived second writer must open the file. Watch between read-only probes.
    if not database.exists():
        yield
        check(not database.exists(), "secondary created a database")
        return
    libc = ctypes.CDLL(None)
    watch = libc.inotify_init1(os.O_CLOEXEC)
    check(watch >= 0, "cannot monitor database")
    try:
        in_open = 0x20
        check(libc.inotify_add_watch(watch, os.fsencode(database), in_open) >= 0, "cannot watch IN_OPEN")
        yield
        check(not select.select([watch], [], [], 0)[0], "database reopened during forwarding")
    finally:
        os.close(watch)


def queue_rows(database, count):
    with closing(sqlite3.connect(database.as_uri() + "?mode=ro", uri=True, timeout=1)) as db:
        rows = db.execute("""
            SELECT q.item_id, t.title, q.item_id=s.current_item_id
            FROM queue_items q JOIN tracks t USING(track_id) JOIN queue_state s USING(queue_id)
            WHERE q.queue_id='local' ORDER BY q.position
        """).fetchall()
    check(len(rows) <= count, "duplicate item in queue")
    return rows if len(rows) == count else None


def exercise_invalid_tail(primary, launch, database, first, second, launch_env):
    wait_for(primary, database.is_file, "profile database")
    # Direct clients bypass CLI preflight. A bad tail must not commit even the valid head.
    # The following valid request is a FIFO barrier for the asynchronous import.
    raw = subprocess.run(
        ["dbus-send", "--session", "--print-reply", "--dest=" + SERVICE,
         "/" + SERVICE.replace(".", "/"), SERVICE + ".OpenFiles",
         "array:string:" + first.as_uri() + "," + (first.parent / "fake.flac").as_uri()],
        env=launch_env, capture_output=True, timeout=5)
    check(raw.returncode == 0, "the valid URI batch was not admitted for media verification")
    launch([second.as_uri()])
    rows = wait_for(primary, lambda: queue_rows(database, 1), "valid batch after invalid tail")
    check([(title, current) for _, title, current in rows] == [(second.name, 1)],
          "bad tail partially committed the first selection")

    # A page plus one exercises more synchronous Database replies than the UI delivery queue can hold.
    batch = [first.parent / f"batch-{i}.flac" for i in range(21)]
    for path in batch:
        shutil.copyfile(first, path)
    launch([str(path) for path in batch] + [batch[0].as_uri()])
    rows = wait_for(primary, lambda: queue_rows(database, 1 + len(batch)), "ordered 21-file batch")
    check([(title, current) for _, title, current in rows] ==
          [(second.name, 0), *((path.name, int(i == 0)) for i, path in enumerate(batch))],
          "batch selection must be ordered, atomic and deduplicated")
    return batch, rows


def exercise_playback(primary, launch, database, first, second):
    wait_for(primary, database.is_file, "profile database")
    launch([first.as_uri(), second.as_uri(), str(first)])
    rows = wait_for(primary, lambda: queue_rows(database, 2), "first batch")
    check([(title, current) for _, title, current in rows] == [(first.name, 1), (second.name, 0)],
          "expected A B with A selected after batch-local deduplication")
    launch(["--open", str(first)])
    later = wait_for(primary, lambda: queue_rows(database, 3), "second batch")
    check([(title, current) for _, title, current in later] == [(first.name, 0), (first.name, 1), (second.name, 0)],
          "expected new A after the current A and before B")
    check([later[0][0], later[2][0]] == [row[0] for row in rows] and len({row[0] for row in later}) == 3,
          "a repeat open must create a distinct item without replacing old entries")


def run(args, root, *, invalid_tail=False):
    env = environment(root, args.playback)
    profile = Path(env["XDG_DATA_HOME"]) / "toneferry"
    database = profile / "toneferry.db"
    media = root / "private media 音乐"
    media.mkdir()
    first, second = media / "甲 100%.flac", media / "乙 #2.flac"
    dataset = os.getenv("TONEFERRY_RAL_DATASET") if args.playback else None
    if dataset:
        base = Path(dataset) / "audio/flac"
        shutil.copyfile(base / "samplelib-3s.flac", first)
        shutil.copyfile(base / "samplelib-6s.flac", second)
    else:
        for path in (first, second):
            shutil.copyfile(args.sample, path)
    fake = media / "fake.flac"
    fake.write_bytes(b"not a FLAC stream")
    wrong = media / "wrong.mp3"
    wrong.write_bytes(fake.read_bytes())
    secrets = [str(media), quote(str(media)), first.name, second.name, fake.name, wrong.name, "private.invalid"]

    def check_output(output):
        check(not any(secret.encode() in output for secret in secrets), "launcher output exposed a file or URI")

    def invoke(argv, success=True, bus=True):
        process = subprocess.run([args.launcher, *argv], cwd=root, capture_output=True, timeout=6,
                                 env=env if bus else dict(env, DBUS_SESSION_BUS_ADDRESS=NO_BUS))
        check_output(process.stdout + process.stderr)
        check(process.returncode == 0 if success else process.returncode > 0, "unexpected launcher exit status")

    target = root / "different"
    (target / "sub").mkdir(parents=True)
    shutil.copyfile(args.sample, target / first.name)
    link = media / "link"
    link.symlink_to(target / "sub", target_is_directory=True)
    ambiguous = link / ".." / first.name
    invalid = [["--unknown"], ["--new-instance"], ["--open"], ["https://private.invalid/file.flac"],
               ["file://private.invalid" + first.as_posix()], [first.as_uri() + "?x=1"],
               [first.as_uri() + "#fragment"], [first.as_uri() + "%00"], [str(wrong)], [str(fake)],
               [first.as_uri(), fake.as_uri()], [str(ambiguous)], [ambiguous.as_uri()],
               [ambiguous.as_uri().replace("/../", "/%2e%2e/")], [str(media / "missing" / ".." / first.name)],
               [first.as_uri()] * 129]
    for case, argv in enumerate(invalid):
        try:
            invoke(argv, success=False)
        except AssertionError as error:
            raise AssertionError(f"invalid case {case}: {error}") from error
        check(not profile.exists(), f"invalid case {case} created persistent state")

    for flag in ("--version", "--help"):
        invoke([flag])
        check(not profile.exists(), "information command created a profile")

    with (root / "output").open("w+b") as output:
        primary = subprocess.Popen([args.launcher], cwd=root, env=env, stdout=output, stderr=subprocess.STDOUT)
        try:
            wait_for(primary, lambda: owner_pid(env) == primary.pid, "primary D-Bus registration")
            # The name may become visible before the UI starts accepting callbacks.
            state = subprocess.run(
                ["dbus-send", "--session", "--print-reply", "--dest=" + SERVICE,
                 "/" + SERVICE.replace(".", "/"), SERVICE + ".GetState"],
                capture_output=True, env=env, timeout=6)
            check(state.returncode == 0 and b'"profile"' in state.stdout, "missing profile digest")
            check(str(profile).encode() not in state.stdout, "GetState exposed data directory")
            lock = profile / "instance.lock"
            with lock.open("rb") as stream:
                check_lock(stream, True)
                inode = lock.stat().st_ino

            def launch(argv, **kwargs):
                with no_new_connections(database):
                    invoke(argv, **kwargs)
                check(owner_pid(env) == primary.pid and lock.stat().st_ino == inode, "primary instance replaced")
                with lock.open("rb") as stream:
                    check_lock(stream, True)

            launch([])
            launch([], success=False, bus=False)
            if invalid_tail:
                batch, original = exercise_invalid_tail(primary, launch, database, first, second, env)
            elif args.playback:
                exercise_playback(primary, launch, database, first, second)
        finally:
            if primary.poll() is None:
                primary.terminate()
                try:
                    primary.wait(timeout=4)
                except subprocess.TimeoutExpired:
                    primary.kill()
                    primary.wait()
            output.seek(0)
            check_output(output.read())
    check(lock.stat().st_ino == inode, "lock inode replaced on exit")
    with lock.open("rb") as stream:
        check_lock(stream, False)

    if args.playback:
        # Restart the same profile with a relative filename, without a session bus.
        with (root / "restart").open("w+b") as output:
            names = [path.name for path in batch] + [batch[0].as_uri()] if invalid_tail else [first.name]
            restarted = subprocess.Popen([args.launcher, *names], cwd=media,
                                         env=dict(env, DBUS_SESSION_BUS_ADDRESS=NO_BUS),
                                         stdout=output, stderr=subprocess.STDOUT)
            try:
                if invalid_tail:
                    # A new request reuses authorized files but must allocate fresh queue items.
                    count = len(original) + len(batch)
                    rows = wait_for(restarted, lambda: queue_rows(database, count), "reopen authorized batch")
                    inserted = rows[2:2 + len(batch)]
                    check([(title, current) for _, title, current in inserted] ==
                          [(path.name, int(i == 0)) for i, path in enumerate(batch)],
                          "reopened batch lost order, selection or request-local deduplication")
                    check(rows[:2] + rows[2 + len(batch):] == [(key, title, 0) for key, title, _ in original],
                          "restart changed the original queue items")
                    check(len({row[0] for row in rows}) == count, "reused a queue item across requests")
                else:
                    rows = wait_for(restarted, lambda: queue_rows(database, 4), "offline restart with a file")
                    check([title for _, title, current in rows if current] == [first.name], "wrong initial selection")
                with no_new_connections(database):
                    invoke([], success=False, bus=False)
                with lock.open("rb") as stream:
                    check_lock(stream, True)
            finally:
                restarted.terminate()
                try:
                    restarted.wait(timeout=4)
                except subprocess.TimeoutExpired:
                    restarted.kill()
                    restarted.wait()
                output.seek(0)
                check_output(output.read())
        check(lock.stat().st_ino == inode, "restart replaced the data-directory lock")


def main():
    parser = argparse.ArgumentParser(description=__doc__)
    parser.add_argument("launcher", type=Path, help="absolute path to the installed toneferry launcher")
    parser.add_argument("sample", type=Path, help="absolute path to the sample FLAC")
    parser.add_argument("--playback", action="store_true",
                        help="use a signed installation and TONEFERRY_TEST_PIPEWIRE_SOCKET to verify queue inserts")
    args = parser.parse_args()
    for path in (args.launcher, args.sample):
        if not path.is_absolute() or not path.is_file():
            parser.error("launcher and sample must be absolute paths to existing files")
    if os.environ.get("TONEFERRY_OPEN_PRIVATE_BUS") != str(os.getppid()):
        os.execvpe("dbus-run-session", ["dbus-run-session", "--", sys.executable, *sys.argv],
                   dict(os.environ, TONEFERRY_OPEN_PRIVATE_BUS=str(os.getpid())))
    with TemporaryDirectory(prefix="toneferry-open-") as directory:
        run(args, Path(directory))
    if args.playback:
        # RAL-LOCAL-02 starts the failed import with a separate, empty profile.
        with TemporaryDirectory(prefix="toneferry-open-invalid-") as directory:
            run(args, Path(directory), invalid_tail=True)
    print("DESKTOP-02/05/08/14 passed" + (" with playback" if args.playback else ""))


if __name__ == "__main__":
    main()
