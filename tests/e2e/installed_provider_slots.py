"""Run the installed maintenance CLI in a disposable profile with two test-signed versions."""

from contextlib import closing
import json
import os
from pathlib import Path
import shutil
import sqlite3
import subprocess
import sys
from tempfile import TemporaryDirectory
import zipfile


def exercise(launcher, installed, root):
    source = Path(__file__).resolve().parents[2] / "plugins/local_file"
    env = dict(HOME=str(root), XDG_DATA_HOME=str(root), PATH=os.defpath)
    database = root / "toneferry/toneferry.db"
    upgrade = "--upgrade-local-provider"
    rollback = "--rollback-local-provider"

    def maintain(command, active, previous, success=True):
        result = subprocess.run([launcher, command], env=env, capture_output=True, timeout=12)
        if result.returncode != (0 if success else 1):
            raise AssertionError((command, result.returncode, result.stderr))
        with closing(sqlite3.connect(database.as_uri() + "?mode=ro", uri=True)) as db:
            slots = db.execute("SELECT active_version,previous_version FROM plugins "
                               "WHERE plugin_id='toneferry.local-file'").fetchall()
            if slots != [(active, previous)]:
                raise AssertionError((command, slots))

    with zipfile.ZipFile(installed) as archive:
        first = json.loads(archive.read("manifest.json"))["version"]
    maintain(upgrade, first, None)
    maintain(rollback, first, None, False)

    # Switch the selector only in the copied test installation.
    prefix, patch = first.rsplit(".", 1)
    second = f"{prefix}.{int(patch) + 1}"
    for filename in ("package.py", "index.js", "manifest.json.in"):
        shutil.copyfile(source / filename, root / filename)
    template = root / "manifest.json.in"
    manifest = json.loads(template.read_bytes())
    manifest["version"] = second
    template.write_text(json.dumps(manifest), encoding="utf-8")
    subprocess.run([sys.executable, root / "package.py", "--test", "--output", root], check=True, timeout=10)
    directory = installed.parent.parent
    candidate = directory / second / installed.name
    candidate.parent.mkdir()
    package = (root / "local-provider.toneplugin").read_bytes()
    candidate.write_bytes(package[:-12])
    link = directory / "distributed"
    link.unlink()
    link.symlink_to(second)
    maintain(upgrade, first, None, False)
    candidate.write_bytes(package)
    maintain(upgrade, second, first)
    # The installed first version still exists. Rollback must use its committed private copy,
    # and even a valid signature for another version cannot substitute for that copy.
    previous = database.parent / "plugins/toneferry.local-file/versions" / first / "provider.zip"
    saved = previous.rename(root / "saved-provider.zip")
    maintain(rollback, second, first, False)
    previous.write_bytes(package)
    previous.chmod(saved.stat().st_mode & 0o777)
    maintain(rollback, second, first, False)
    saved.replace(previous)
    maintain(rollback, first, second)
    maintain(upgrade, second, first)


if __name__ == "__main__":
    with TemporaryDirectory() as temporary:
        root = Path(temporary)
        launcher, installed = map(Path, sys.argv[1:])
        private = root / "install"
        binary = private / "bin"
        binary.mkdir(parents=True)
        for name in ("toneferry_desktop", "toneferry_quickjs_startup_worker"):
            shutil.copy2(launcher.parent / name, binary / name)
        (binary / "toneferry").symlink_to("toneferry_desktop")
        archive = private / installed.relative_to(launcher.parent.parent)
        archive.parent.mkdir(parents=True)
        shutil.copy2(installed, archive)
        (archive.parent.parent / "distributed").symlink_to(archive.parent.name)
        exercise(binary / "toneferry", archive, root)
