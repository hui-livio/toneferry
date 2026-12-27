"""The build-tree launchers must work from any CWD, including after relocation."""
from contextlib import closing
import os
from pathlib import Path
import shutil
import sqlite3
import subprocess
import sys
import tempfile
import time


def exercise(executable, home, pin, archive, success=True):
    home.mkdir()
    env = {"HOME": str(home), "XDG_DATA_HOME": str(home), "PATH": os.defpath,
           "QT_QPA_PLATFORM": "offscreen", "PULSE_SERVER": "unix:/dev/null",
           "DBUS_SESSION_BUS_ADDRESS": "unix:path=/dev/null"}
    profile = home / "toneferry"
    if not success:
        result = subprocess.run([executable, "--upgrade-local-provider"], cwd=home, capture_output=True,
                                env=env, timeout=20)
        if result.returncode != 1 or b"plugin.package_version_unavailable" not in result.stderr:
            raise AssertionError(result.stderr)
        return

    # Launch without maintenance flags. A window alone does not prove first-use registration.
    with subprocess.Popen([executable], cwd=home, env=env) as desktop:
        try:
            deadline = time.monotonic() + 15
            while time.monotonic() < deadline:
                if desktop.poll() is not None:
                    raise AssertionError("Desktop exited during first use")
                if (profile / "toneferry.db").exists():
                    try:
                        with closing(sqlite3.connect((profile / "toneferry.db").as_uri() + "?mode=ro",
                                                     uri=True, timeout=1)) as db:
                            rows = db.execute("SELECT pinned_signer_public_key, active_version FROM plugins "
                                              "WHERE plugin_id='toneferry.local-file'").fetchall()
                        if rows and rows[0][1]:
                            break
                    except sqlite3.OperationalError:
                        pass  # First-use schema migration can still be in progress.
                time.sleep(0.05)
            else:
                raise AssertionError("No committed local provider after startup")
        finally:
            desktop.terminate()
            try:
                desktop.wait(timeout=5)
            except subprocess.TimeoutExpired:
                desktop.kill()
    if len(rows) != 1 or rows[0][0] != bytes.fromhex(pin):
        raise AssertionError("Unexpected local provider binding")
    selected = profile / "plugins/toneferry.local-file/versions" / rows[0][1] / "provider.zip"
    if selected.read_bytes() != archive.read_bytes():
        raise AssertionError("Unexpected provider payload")


if __name__ == "__main__":
    build, archive, pin = Path(sys.argv[1]), Path(sys.argv[2]), sys.argv[3]
    with tempfile.TemporaryDirectory() as directory:
        root = Path(directory)
        exercise(build / "toneferry_desktop", root / "original", pin, archive)
        moved = root / "relocated desktop"
        for name in ("bin", "share"):
            shutil.copytree(build / name, moved / name, symlinks=True)
        exercise(moved / "bin/toneferry", root / "fresh", pin, archive)
        (moved / "share/toneferry/plugins/local-file/distributed").unlink()
        exercise(moved / "bin/toneferry", root / "missing", pin, archive, False)
