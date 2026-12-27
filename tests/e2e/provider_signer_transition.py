"""Check B6 signer isolation and backup recovery with existing signed Release builds."""

import argparse
from contextlib import closing
import hashlib
import os
from pathlib import Path
import shutil
import sqlite3
import subprocess
from tempfile import TemporaryDirectory


ROOT = Path(__file__).resolve().parents[2]
TEST_PIN = "197f6b23e16c8532c6abc838facd5ea789be0c76b2920334039bfa8b3d368d61"
PROVIDER = "toneferry.local-file"


def stage_binaries(build, prefix):
    # Use copied artifacts, never write the build's install manifest or update the real profile.
    binary = prefix / "bin"
    binary.mkdir(parents=True)
    for name in ("toneferry_desktop", "toneferry_quickjs_startup_worker", "toneferry-db"):
        shutil.copy2(build / name, binary / name)
    (binary / "toneferry").symlink_to("toneferry_desktop")
    return binary


def stage(build, prefix):
    binary = stage_binaries(build, prefix)
    shutil.copytree(build / "src/ui/desktop/provider-stage/Release",
                    prefix / "share/toneferry/plugins/local-file", symlinks=True)
    return binary


def snapshot(database):
    with closing(sqlite3.connect(database.as_uri() + "?mode=ro", uri=True)) as db:
        return (db.execute("SELECT * FROM plugins ORDER BY plugin_id").fetchall(),
                db.execute("SELECT * FROM plugin_versions ORDER BY plugin_id,version").fetchall())


def digest(file):
    return hashlib.sha256(file.read_bytes()).digest()


def exercise(home, current, other, pin, signer):
    home.mkdir()
    env = {"HOME": str(home), "XDG_DATA_HOME": str(home), "PATH": os.defpath}
    profile = home / "toneferry"
    database = profile / "toneferry.db"

    def invoke(*args, reject=False):
        result = subprocess.run(args, cwd=home, env=env, capture_output=True, text=True, timeout=15)
        if reject:
            if result.returncode != 1 or "ToneFerry: plugin.slot_binding" not in result.stderr.splitlines():
                raise AssertionError((args, result.returncode, result.stderr))
        else:
            result.check_returncode()
        return result.stdout

    invoke(current / "toneferry", "--upgrade-local-provider")
    before = snapshot(database)
    with closing(sqlite3.connect(database.as_uri() + "?mode=ro", uri=True)) as db:
        rows = db.execute("SELECT pinned_signer_public_key, signer_key_id, active_version, previous_version "
                          "FROM plugins WHERE plugin_id=?", (PROVIDER,)).fetchall()
    distributed = current.parent / "share/toneferry/plugins/local-file/distributed"
    version = str(distributed.readlink())
    if rows != [(bytes.fromhex(pin), signer, version, None)]:
        raise AssertionError(("unexpected initial binding", rows))
    versions = profile / "plugins" / PROVIDER / "versions"
    original = digest(distributed / "local-provider.zip")
    backup = Path(invoke(current / "toneferry-db", "backup").strip().removeprefix("Backup created at "))
    if not backup.resolve().is_relative_to(profile):
        raise AssertionError("Backup escaped disposable profile")
    saved = digest(backup)

    def check_unchanged():
        files = {path.relative_to(versions): digest(path) for path in versions.rglob("*") if path.is_file()}
        if snapshot(database) != before or digest(backup) != saved or files != {Path(version) / "provider.zip": original}:
            raise AssertionError("Signer change modified binding, recovery backup or private archive")

    for operation in ("--upgrade-local-provider", "--rollback-local-provider"):
        invoke(other / "toneferry", operation, reject=True)
        check_unchanged()

    # Restoring with the other build must produce a candidate without repinning the original identity.
    invoke(other / "toneferry-db", "restore", backup)
    if snapshot(profile / "toneferry.db.restore") != before:
        raise AssertionError("Recovery candidate lost the original signer or slots")
    check_unchanged()
    invoke(current / "toneferry", "--upgrade-local-provider")
    print(f"{signer}: upgrade and rollback rejected the other signer, backup and retry passed")


if __name__ == "__main__":
    parser = argparse.ArgumentParser(description=__doc__)
    parser.add_argument("test_build", type=Path)
    parser.add_argument("official_build", type=Path)
    args = parser.parse_args()
    with TemporaryDirectory() as directory:
        root = Path(directory).resolve()
        test = stage(args.test_build, root / "test")
        official = stage(args.official_build, root / "official")
        exercise(root / "test-home", test, official, TEST_PIN, "toneferry.test")
        exercise(root / "official-home", official, test,
                 (ROOT / "keys/official-plugin.pub").read_text().strip(), "toneferry.official")
