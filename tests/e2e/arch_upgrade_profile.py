"""Run after each Arch install in an isolated root, reusing one disposable profile."""

import argparse
from contextlib import closing
import hashlib
import json
import os
from pathlib import Path
import shutil
import sqlite3
import subprocess
from tempfile import TemporaryDirectory


PROVIDER = "toneferry.local-file"
SIGNER = "toneferry.official"
VERSION = "1.1.0"


def digest(path):
    return hashlib.sha256(path.read_bytes()).hexdigest()


def snapshot(path, pin):
    with closing(sqlite3.connect(path.as_uri() + "?mode=ro", uri=True)) as db:
        if db.execute("PRAGMA integrity_check").fetchall() != [("ok",)] or db.execute("PRAGMA foreign_key_check").fetchall():
            raise AssertionError(f"Invalid database: {path.name}")
        bindings = db.execute("SELECT plugin_id, pinned_signer_public_key, signer_key_id, active_version, "
                              "previous_version, state FROM plugins").fetchall()
        if bindings != [(PROVIDER, pin, SIGNER, VERSION, None, "enabled")]:
            raise AssertionError(f"Unexpected provider binding: {path.name}")
        versions = db.execute("SELECT * FROM plugin_versions ORDER BY plugin_id, version").fetchall()
        if len(versions) != 1 or versions[0][:2] != (PROVIDER, VERSION):
            raise AssertionError(f"Unexpected version history: {path.name}")
        return versions


def exercise(home, pin, archive_sha256):
    home.mkdir(mode=0o700, exist_ok=True)
    record = home / "baseline.json"
    profile = home / "toneferry"
    live = profile / "toneferry.db"
    private = profile / "plugins" / PROVIDER / "versions" / VERSION / "provider.zip"
    binary = Path(shutil.which("toneferry")).resolve().parent
    distributed = binary.parent / "share/toneferry/plugins/local-file/distributed/local-provider.zip"
    if digest(distributed) != archive_sha256:
        raise AssertionError("Unexpected installed provider archive")

    def run(tool, *args):
        env = dict(HOME=str(home), XDG_DATA_HOME=str(home), PATH=os.defpath)
        return subprocess.check_output([binary / tool, *args], cwd=home, env=env, text=True, timeout=15).strip()

    def check_live():
        if digest(backup) != saved or digest(private) != archive_sha256 or snapshot(live, pin) != expected:
            raise AssertionError("Backup, private archive or live provider history changed")

    if not record.exists():
        if any(home.iterdir()):
            raise AssertionError("Expected an empty disposable profile for the first install")
        run("toneferry", "--upgrade-local-provider")
        backup = Path(run("toneferry-db", "backup").removeprefix("Backup created at "))
        relative = backup.resolve().relative_to(profile)
        snapshot(backup, pin)
        record.write_text(json.dumps({"backup": str(relative), "sha256": digest(backup)}))

    baseline = json.loads(record.read_text())
    backup = (profile / baseline["backup"]).resolve()
    if not backup.is_relative_to(profile) or digest(backup) != baseline["sha256"]:
        raise AssertionError("Invalid baseline backup")
    saved = baseline["sha256"]
    expected = snapshot(backup, pin)
    # Detect a missing private copy before an idempotent upgrade could recreate it.
    check_live()
    run("toneferry", "--upgrade-local-provider")
    check_live()
    run("toneferry-db", "restore", backup)
    # Keep SQLite sidecars created by inspection away from the next restore destination.
    with TemporaryDirectory(dir=home) as directory:
        restored = (profile / "toneferry.db.restore").rename(Path(directory) / "candidate.db")
        if snapshot(restored, pin) != expected:
            raise AssertionError("Recovery candidate lost the original provider history")
    check_live()
    print(run("toneferry", "--version"), "binding, archive, backup and recovery candidate verified")


if __name__ == "__main__":
    parser = argparse.ArgumentParser(description=__doc__)
    parser.add_argument("home", type=Path)
    parser.add_argument("public_key", type=bytes.fromhex)
    parser.add_argument("archive_sha256")
    args = parser.parse_args()
    exercise(args.home.resolve(), args.public_key, args.archive_sha256)
