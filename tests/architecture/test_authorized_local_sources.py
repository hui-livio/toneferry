"""S4-B2 design probe for the documented local source query on the real schema."""

from contextlib import closing
from pathlib import Path
import re
import sqlite3
import tempfile
import unittest


ROOT = Path(__file__).resolve().parents[2]
DDL = (ROOT / "src/core/data/migrations/0001_initial.sql").read_text(encoding="utf-8")
DOC = (ROOT / "docs/s4_authorization.md").read_text(encoding="utf-8")
(PAGE,) = re.findall(r"^```sql\n(SELECT s\.stable_id,.*?)\n```$", DOC, re.M | re.S)
LOCAL = "toneferry.local-file"
OTHER = "test.other"


def connect(path):
    db = sqlite3.connect(path)
    db.execute("PRAGMA foreign_keys = ON")
    return db


def page(db, after="", limit=1, owner=LOCAL):
    rows = db.execute(PAGE, {"owner": owner, "after": after, "fetch": limit + 1}).fetchall()
    return [row[0] for row in rows[:limit]], len(rows) > limit


class AuthorizedLocalSourcesTest(unittest.TestCase):
    def setUp(self):
        directory = tempfile.TemporaryDirectory()
        self.addCleanup(directory.cleanup)
        self.path = Path(directory.name) / "library.db"
        with closing(connect(self.path)) as db:
            db.executescript(DDL)
            db.execute(
                "INSERT INTO accounts(account_id,provider_id,provider_account_key,display_name,profile_json,"
                "auth_state,auth_epoch,permissions_json,is_default,created_at,updated_at) "
                "VALUES ('private',?,'key','test','{}','active',0,'{}',0,0,0)", (LOCAL,)
            )
            # Insert eligible sources out of order and bind both to the same track.
            db.execute("INSERT INTO tracks(track_id,title,version_json,created_at,updated_at) "
                       "VALUES ('t','same','{}',0,0)")
            for asset, state, owner, source, account in [
                ("7", "active", LOCAL, LOCAL, None),
                ("1", "staged", LOCAL, LOCAL, None),
                ("2", "revoked_pending", LOCAL, LOCAL, None),
                ("3", "revoked", LOCAL, LOCAL, None),
                ("4", "active", OTHER, LOCAL, None),
                ("5", "active", LOCAL, None, None),
                ("6", "active", LOCAL, OTHER, None),
                ("8", "active", OTHER, OTHER, None),
                ("9", "active", LOCAL, LOCAL, "private"),
                ("0", "active", LOCAL, LOCAL, None),
            ]:
                db.execute(
                    "INSERT INTO local_assets(asset_id,provider_id,display_name,path_hint,media_identity_json,"
                    "authorization_state,created_at,updated_at) VALUES (?,?,'same.flac','hidden','{}',?,0,0)",
                    (asset, owner, state),
                )
                if source is not None:
                    db.execute(
                        "INSERT INTO track_sources(source_id,track_id,provider_id,account_id,stable_id,"
                        "quality_json,match_json,capabilities_json,availability,revision,updated_at) "
                        "VALUES (?,'t',?,?,?,'{}','{}','{}','available',0,0)",
                        ("source-" + asset, source, account, asset),
                    )
            db.commit()

    def test_only_active_public_sources_owned_by_the_caller(self):
        with closing(connect(self.path)) as db:
            self.assertEqual(page(db, limit=20), (["0", "7"], False))
            self.assertEqual(page(db, owner=OTHER), (["8"], False))

    def test_page_boundary_keeps_distinct_sources_of_one_track(self):
        with closing(connect(self.path)) as db:
            self.assertEqual(page(db), (["0"], True))
            self.assertEqual(page(db, after="0"), (["7"], False))
            self.assertEqual(page(db, after="7"), ([], False))
            db.execute("UPDATE local_assets SET authorization_state='active' WHERE asset_id='1'")
            rows = db.execute(PAGE, {"owner": LOCAL, "after": "", "fetch": 2}).fetchall()
            self.assertEqual([row[0] for row in rows], ["0", "1"])

    def test_revocation_between_pages_survives_reopen_and_cleanup(self):
        with closing(connect(self.path)) as db:
            self.assertEqual(page(db), (["0"], True))
            db.execute("UPDATE local_assets SET authorization_state='revoked_pending' WHERE asset_id='7'")
            db.commit()
            self.assertEqual(page(db, after="0"), ([], False))
        with closing(connect(self.path)) as db:
            self.assertEqual(page(db), (["0"], False))
            db.execute("UPDATE local_assets SET authorization_state='revoked',path_hint='' WHERE asset_id='7'")
            db.commit()
        with closing(connect(self.path)) as db:
            self.assertEqual(page(db), (["0"], False))


if __name__ == "__main__":
    unittest.main()
