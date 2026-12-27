"""Exercise B6 with a Release build and two existing, independently signed local archives."""

import argparse
from contextlib import closing
import json
import os
from pathlib import Path
import re
import shutil
import sqlite3
import subprocess
from tempfile import TemporaryDirectory
from zipfile import ZipFile

from provider_signer_transition import PROVIDER, ROOT, TEST_PIN, digest, snapshot, stage_binaries


def stage_archive(source, directory, signer):
    # Only derive a safe staging name here. The desktop verifies each signature on upgrade.
    with ZipFile(source) as archive:
        manifest = json.loads(archive.read("manifest.json"))
    if manifest["id"] != PROVIDER or manifest["signer"]["keyId"] != signer:
        raise ValueError(f"Expected {PROVIDER} signed by {signer}")
    version = manifest["version"]
    if not re.fullmatch(r"(?:0|[1-9][0-9]*)(?:\.(?:0|[1-9][0-9]*)){2}", version):
        raise ValueError("Expected a stable local provider version")
    destination = directory / version / "local-provider.zip"
    destination.parent.mkdir(parents=True, exist_ok=True)
    shutil.copyfile(source, destination)
    return version, digest(destination)


def exercise(root, build, old, new, test):
    signer = "toneferry.test" if test else "toneferry.official"
    pin = TEST_PIN if test else (ROOT / "keys/official-plugin.pub").read_text().strip()
    directory = root / "install/share/toneferry/plugins/local-file"
    first, original = stage_archive(old, directory, signer)
    second, candidate = stage_archive(new, directory, signer)
    if tuple(map(int, first.split("."))) >= tuple(map(int, second.split("."))):
        raise ValueError("Expected two versions in increasing order")
    binary = stage_binaries(build, root / "install")
    selector = directory / "distributed"
    profile = root / "toneferry"
    versions = profile / "plugins" / PROVIDER / "versions"
    database = profile / "toneferry.db"
    env = dict(HOME=str(root), XDG_DATA_HOME=str(root), PATH=os.defpath)

    def run(*args, missing=False):
        result = subprocess.run(args, cwd=root, env=env, capture_output=True, text=True, timeout=15)
        if missing:
            if result.returncode != 1 or "ToneFerry: plugin.package_unavailable" not in result.stderr.splitlines():
                raise AssertionError((result.returncode, result.stderr))
        elif result.returncode:
            raise AssertionError((args[1], result.returncode, result.stderr))
        return result.stdout

    def check(active, previous):
        with closing(sqlite3.connect(database.as_uri() + "?mode=ro", uri=True)) as db:
            rows = db.execute("SELECT pinned_signer_public_key, signer_key_id, active_version, previous_version "
                              "FROM plugins WHERE plugin_id=?", (PROVIDER,)).fetchall()
        if rows != [(bytes.fromhex(pin), signer, active, previous)]:
            raise AssertionError(("Unexpected signer or version slots", rows))
        if digest(versions / first / "provider.zip") != original:
            raise AssertionError("Original private archive changed")
        if previous and digest(versions / second / "provider.zip") != candidate:
            raise AssertionError("Candidate private archive changed")

    upgrade = (binary / "toneferry", "--upgrade-local-provider")
    rollback = (binary / "toneferry", "--rollback-local-provider")
    selector.symlink_to(first)
    run(*upgrade)
    check(first, None)
    before = snapshot(database)
    backup = Path(run(binary / "toneferry-db", "backup").strip().removeprefix("Backup created at "))
    if not backup.resolve().is_relative_to(profile):
        raise AssertionError("Backup escaped disposable profile")
    saved = digest(backup)

    selector.unlink()
    selector.symlink_to(second)
    run(*upgrade)
    check(second, first)
    upgraded = snapshot(database)

    # The installed first version still exists. Only its committed private copy may be used.
    private = versions / first / "provider.zip"
    hidden = private.rename(root / "hidden.zip")
    run(*rollback, missing=True)
    if snapshot(database) != upgraded or private.exists():
        raise AssertionError("Failed rollback changed the committed state")
    hidden.replace(private)
    check(second, first)
    run(*rollback)
    check(first, second)
    run(*upgrade)
    check(second, first)

    live = snapshot(database)
    run(binary / "toneferry-db", "restore", backup)
    if snapshot(profile / "toneferry.db.restore") != before or digest(backup) != saved:
        raise AssertionError("Backup changed or recovery candidate lost the original binding")
    if snapshot(database) != live:
        raise AssertionError("Restore modified the active slots")
    check(second, first)
    print(f"{signer}: {first} ({original.hex()}) -> {second} ({candidate.hex()})")
    print("Upgrade, missing archive rejection, rollback, re-upgrade and backup recovery passed")


if __name__ == "__main__":
    parser = argparse.ArgumentParser(description=__doc__)
    parser.add_argument("build", type=Path)
    parser.add_argument("old", type=Path)
    parser.add_argument("new", type=Path)
    parser.add_argument("--test", action="store_true", help="Require test signatures instead of official signatures")
    args = parser.parse_args()
    with TemporaryDirectory() as temporary:
        exercise(Path(temporary).resolve(), args.build, args.old, args.new, args.test)
