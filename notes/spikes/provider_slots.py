"""Exercise signed archive publication in private temporary directories on Linux."""

import hashlib
import os
import select
import subprocess
import sys
import tempfile
import unittest
import zipfile
from contextlib import closing
from pathlib import Path
from unittest.mock import patch

from provider_rollback import PLUGIN, SCHEMA, connect, switch

A, B = "1.0.0", "2.0.0"
TOOL, SIGN, PROBE, WORKER = (Path(arg).resolve() for arg in sys.argv[1:5])
del sys.argv[1:5]


def preflight(archive, pin):
    subprocess.run([PROBE, WORKER, archive, pin], check=True, timeout=12, capture_output=True)


def sync(path):
    fd = os.open(path, os.O_RDONLY)
    try:
        os.fsync(fd)
    finally:
        os.close(fd)


def enabled(root, pin):
    with closing(connect(root / "test.db")) as db:
        row = db.execute("SELECT state FROM plugins WHERE plugin_id=? AND pinned_signer_public_key=?",
                         (PLUGIN, bytes.fromhex(pin))).fetchone()
    if not row or row[0] not in ("enabled", "disabled"):
        raise ValueError("missing or invalid activation")
    return row[0] == "enabled"


def stage(root, source, expected, crash=None):
    pin = (root / "pin").read_text().strip()
    with tempfile.TemporaryDirectory(dir=root) as tmp:
        subprocess.run([TOOL, source, pin, tmp], check=True, timeout=10, capture_output=True)
        version = os.readlink(Path(tmp) / "distributed")
        if version not in (A, B):
            raise ValueError("unexpected fixture")
        verified = Path(tmp) / version / "local-provider.zip"
        digest = hashlib.sha256(verified.read_bytes()).hexdigest()
        directory = root / "versions" / version
        if directory.exists():
            if (directory / "provider.zip").read_bytes() != verified.read_bytes():
                raise ValueError("different bytes")
        else:
            archive = verified.rename(verified.with_name("provider.zip"))
            sync(archive)
            sync(archive.parent)
            if crash == "staged":
                os._exit(70)
            archive.parent.rename(directory)
            sync(directory.parent)
            if crash == "published":
                os._exit(73)
        if enabled(root, pin):
            preflight(directory / "provider.zip", pin)
        with closing(connect(root / "test.db")) as db:
            switch(db, version, digest, expected=expected, key=bytes.fromhex(pin),
                   pin=bytes.fromhex(pin), crash=crash)


class Slots(unittest.TestCase):
    def setUp(self):
        base = tempfile.TemporaryDirectory()
        self.addCleanup(base.cleanup)
        self.root = Path(base.name)
        (self.root / "versions").mkdir()
        subprocess.run([SIGN], env=dict(os.environ, SLOT_FIXTURES=base.name), check=True, timeout=10,
                       stdout=subprocess.DEVNULL)
        self.pin = (self.root / "pin").read_text().strip()
        with closing(connect(self.root / "test.db")) as db, db:
            db.executescript(SCHEMA.read_text())
            db.execute("""INSERT INTO plugins
                (plugin_id, pinned_signer_public_key, state, manifest_json, installed_at, updated_at)
                VALUES (?, ?, 'enabled', '{}', 0, 0)""", (PLUGIN, bytes.fromhex(self.pin)))
        stage(self.root, self.root / f"{A}.zip", None)
        self.candidate = self.root / f"{B}.zip"

    def recover(self, active, previous):
        with closing(connect(self.root / "test.db")) as db:
            row = db.execute("""SELECT p.active_version, p.previous_version, v.package_path,
                p.package_digest, v.package_digest FROM plugins p JOIN plugin_versions v
                ON p.plugin_id=v.plugin_id AND p.active_version=v.version""").fetchone()
        self.assertEqual(row[:2], (active, previous))
        archive = self.root / row[2]
        digest = hashlib.sha256(archive.read_bytes()).hexdigest()
        self.assertEqual(row[3:], (digest, digest))
        with tempfile.TemporaryDirectory(dir=self.root) as tmp:
            subprocess.run([TOOL, archive, self.pin, tmp], check=True, timeout=10)
            self.assertEqual(os.readlink(Path(tmp) / "distributed"), active)
        if enabled(self.root, self.pin):
            preflight(archive, self.pin)

    def test_disabled_switch_never_starts_worker(self):
        with closing(connect(self.root / "test.db")) as db:
            with db:
                db.execute("UPDATE plugins SET state='disabled' WHERE plugin_id=?", (PLUGIN,))
            with patch(__name__ + ".preflight", side_effect=AssertionError("disabled worker")):
                stage(self.root, self.candidate, A)
                self.recover(B, A)
                stage(self.root, self.root / "versions" / A / "provider.zip", B)
                self.recover(A, B)
            self.assertFalse(enabled(self.root, self.pin))
            with db:
                db.execute("UPDATE plugins SET state='enabled' WHERE plugin_id=?", (PLUGIN,))
            self.recover(A, B)

    def test_interruption(self):
        for point, status in (("staged", 70), ("published", 73), ("before", 71), ("after", 72)):
            child = subprocess.run(
                [sys.executable, "-B", __file__, TOOL, SIGN, PROBE, WORKER, "--child", self.root, point],
                timeout=25,
            )
            self.assertEqual(child.returncode, status)
            self.assertEqual((self.root / "versions" / B).exists(), point != "staged")
            self.recover(*((B, A) if point == "after" else (A, None)))
        stage(self.root, self.root / "versions" / A / "provider.zip", B)
        self.recover(A, B)

    def test_failed_preflight(self):
        with self.assertRaises(subprocess.CalledProcessError) as rejected:
            stage(self.root, self.root / "broken.zip", A)
        self.assertEqual(rejected.exception.cmd[0], PROBE)
        self.assertEqual(rejected.exception.stderr.strip(), b"plugin.runtime_initialize_failed")
        self.assertTrue((self.root / "versions" / B / "provider.zip").is_file())
        self.recover(A, None)

    def test_live_session_survives_failed_candidate(self):
        active = self.root / "versions" / A / "provider.zip"
        with subprocess.Popen([PROBE, WORKER, active, self.pin, "--live"],
                              stdin=subprocess.PIPE, stdout=subprocess.PIPE) as session:
            try:
                self.assertTrue(select.select([session.stdout], [], [], 10)[0])
                self.assertEqual(session.stdout.readline(), b"ready\n")
                with self.assertRaises(subprocess.CalledProcessError) as rejected:
                    stage(self.root, self.root / "broken.zip", A)
                self.assertEqual(rejected.exception.cmd[0], PROBE)
                self.assertEqual(rejected.exception.stderr.strip(), b"plugin.runtime_initialize_failed")
                session.communicate(b"retry\n", timeout=12)
                self.assertEqual(session.returncode, 0)
            finally:
                if session.poll() is None:
                    session.kill()
        self.recover(A, None)

    def test_invalid_archive(self):
        with zipfile.ZipFile(self.candidate) as archive:
            files = {name: archive.read(name) for name in archive.namelist()}
        files["index.js"] += b"// modified"
        with zipfile.ZipFile(self.candidate, "w") as archive:
            for name, data in files.items():
                archive.writestr(name, data)
        with self.assertRaises(subprocess.CalledProcessError) as rejected:
            stage(self.root, self.candidate, A)
        self.assertEqual(rejected.exception.cmd[0], TOOL)
        self.assertFalse((self.root / "versions" / B).exists())
        self.recover(A, None)


if __name__ == "__main__":
    if sys.argv[1] == "--child":
        root = Path(sys.argv[2])
        stage(root, root / f"{B}.zip", A, sys.argv[3])
    else:
        unittest.main()
