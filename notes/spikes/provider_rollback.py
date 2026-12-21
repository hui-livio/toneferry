"""T12.3 SQLite spike. The verifier verdict is synthetic, never run a Worker."""

import os
import sqlite3
import subprocess
import sys
import tempfile
import unittest
from contextlib import closing
from pathlib import Path

SCHEMA = Path(__file__).resolve().parents[2] / "src/core/data/migrations/0001_initial.sql"
PLUGIN = "toneferry.local-file"
KEY = bytes(range(32))


def connect(path):
    db = sqlite3.connect(path)
    db.execute("PRAGMA foreign_keys=ON")
    return db


def switch(db, version, digest, *, expected, verified=True, key=KEY, pin=KEY, crash=None):
    if not verified or key != pin:
        raise ValueError("rejected candidate")
    with db:
        db.execute("BEGIN IMMEDIATE")
        row = db.execute(
            "SELECT pinned_signer_public_key, active_version FROM plugins WHERE plugin_id=?",
            (PLUGIN,),
        ).fetchone()
        if not row or row[0] != key:
            raise ValueError("missing or mismatched binding")
        stored = db.execute(
            "SELECT package_digest, trust_state FROM plugin_versions WHERE plugin_id=? AND version=?",
            (PLUGIN, version),
        ).fetchone()
        if stored and stored != (digest, "Trusted"):
            raise ValueError("version conflict")
        if row[1] == version:
            return
        if row[1] != expected:
            raise ValueError("stale active version")
        if not stored:
            db.execute(
                """INSERT INTO plugin_versions
                   (plugin_id, version, package_path, package_digest, signer_key_id,
                    signer_public_key_fingerprint, trust_state, manifest_json, health_state, installed_at)
                   VALUES (?, ?, ?, ?, 'test', 'fixture', 'Trusted', '{}', 'ready', 1)""",
                (PLUGIN, version, f"versions/{version}/provider.zip", digest),
            )
        db.execute(
            """UPDATE plugins SET previous_version=active_version, active_version=?,
               package_digest=?, signer_key_id='test', manifest_json='{}', updated_at=updated_at+1
               WHERE plugin_id=?""",
            (version, digest, PLUGIN),
        )
        if crash == "before":
            os._exit(71)
    if crash == "after":
        os._exit(72)


class Rollback(unittest.TestCase):
    def setUp(self):
        directory = tempfile.TemporaryDirectory()
        self.addCleanup(directory.cleanup)
        self.path = Path(directory.name) / "test.db"
        with closing(connect(self.path)) as db, db:
            db.executescript(SCHEMA.read_text(encoding="utf-8"))
            db.execute(
                """INSERT INTO plugins
                   (plugin_id, pinned_signer_public_key, state, manifest_json, installed_at, updated_at)
                   VALUES (?, ?, 'enabled', '{}', 0, 0)""",
                (PLUGIN, KEY),
            )
            db.commit()
            switch(db, "A", "a", expected=None)

    def check_slots(self, active, previous, state="enabled"):
        with closing(connect(self.path)) as db:
            self.assertEqual(db.execute("PRAGMA foreign_key_check").fetchall(), [])
            self.assertEqual(
                db.execute("SELECT active_version, previous_version, state, package_digest FROM plugins").fetchall(),
                [(active, previous, state, active.lower())],
            )
            self.assertEqual(
                set(db.execute("SELECT version, package_digest FROM plugin_versions")),
                {(active, active.lower())} | ({(previous, previous.lower())} if previous else set()),
            )

    def test_rejected_candidate(self):
        with closing(connect(self.path)) as db:
            for options in ({"verified": False}, {"key": bytes(32)}):
                with self.assertRaises(ValueError):
                    switch(db, "B", "b", expected="A", **options)
            with self.assertRaises(ValueError):
                switch(db, "A", "changed", expected="A")
        self.check_slots("A", None)

    def test_disable_upgrade_retry_and_rollback(self):
        with closing(connect(self.path)) as db:
            with db:
                db.execute("UPDATE plugins SET state='disabled'")
            switch(db, "B", "b", expected="A")
            switch(db, "B", "b", expected="A")
            self.check_slots("B", "A", "disabled")
            switch(db, "A", "a", expected="B")
        self.check_slots("A", "B", "disabled")

    def test_stale_request(self):
        with closing(connect(self.path)) as db:
            switch(db, "B", "b", expected="A")
            with self.assertRaisesRegex(ValueError, "stale"):
                switch(db, "C", "c", expected="A")
        self.check_slots("B", "A")

    def test_process_exit(self):
        for stage, code, slots in [("before", 71, ("A", None)), ("after", 72, ("B", "A"))]:
            result = subprocess.run(
                [sys.executable, __file__, "--child", str(self.path), stage], timeout=10, check=False
            )
            self.assertEqual(result.returncode, code)
            self.check_slots(*slots)


if __name__ == "__main__":
    if sys.argv[1:2] == ["--child"]:
        switch(connect(sys.argv[2]), "B", "b", expected="A", crash=sys.argv[3])
    else:
        unittest.main()
