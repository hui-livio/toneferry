"""Exercise plugin storage constraints in the executable initial migration."""

from contextlib import closing
from pathlib import Path
import sqlite3
import unittest


MIGRATION = Path(__file__).resolve().parents[2] / 'src/core/data/migrations/0001_initial.sql'
DDL = MIGRATION.read_text(encoding='utf-8')
INSERT = 'INSERT INTO plugin_storage VALUES (?, ?, ?, ?, ?, 0)'
SELECT = '''SELECT plugin_id, storage_version, key, value_blob FROM plugin_storage
            ORDER BY plugin_id, storage_version, key'''
VALUE_LIMIT = 256 * 1024


def connect() -> sqlite3.Connection:
    """Open a private database and seed two plugin IDs and two installed versions."""
    db = sqlite3.connect(':memory:')
    db.execute('PRAGMA foreign_keys = ON')
    db.executescript(DDL)
    with db:
        db.executemany(
            '''INSERT INTO plugins (plugin_id, pinned_signer_public_key, active_version,
                                    previous_version, state, manifest_json, installed_at, updated_at)
               VALUES (?, zeroblob(32), 'v2', 'v1', 'enabled', '{}', 0, 0)''',
            [('local',), ('other',)],
        )
        db.executemany(
            '''INSERT INTO plugin_versions
               VALUES (?, ?, 'fixture.zip', 'digest', 'signer', 'fingerprint',
                       'Trusted', NULL, '{}', 'healthy', 0)''',
            [(plugin, version) for plugin in ('local', 'other') for version in ('v1', 'v2')],
        )
    return db


class PluginStorageSchemaTest(unittest.TestCase):
    def test_pinned_signer_key_requires_a_32_byte_blob(self) -> None:
        with closing(connect()) as db:
            for value in ('x' * 32, b'x' * 31, b'x' * 33):
                with self.subTest(value=value):
                    with self.assertRaises(sqlite3.IntegrityError), db:
                        db.execute("UPDATE plugins SET pinned_signer_public_key = ? WHERE plugin_id = 'local'", (value,))
            self.assertEqual(db.execute("SELECT pinned_signer_public_key FROM plugins WHERE plugin_id = 'local'")
                             .fetchone(), (bytes(32),))

    def test_size_matches_the_blob_and_per_value_limit(self) -> None:
        with closing(connect()) as db:
            largest = bytes(VALUE_LIMIT)
            db.execute(INSERT, ('local', 'v2', 'limit', largest, len(largest)))
            db.commit()
            invalid = [(b'abc', 1), (b'abc', -1), (b'abc', 3.5), ('abc', 3),
                       (largest + b'x', VALUE_LIMIT + 1)]
            for index, (blob, size) in enumerate(invalid):
                with self.subTest(value_type=type(blob).__name__, size=size):
                    with self.assertRaises(sqlite3.IntegrityError), db:
                        db.execute(INSERT, ('local', 'v2', f'invalid-{index}', blob, size))
            rows = db.execute('SELECT value_size, length(value_blob) FROM plugin_storage').fetchall()
            self.assertEqual(rows, [(VALUE_LIMIT, VALUE_LIMIT)])

    def test_version_swap_disable_and_uninstall_preserve_the_expected_scope(self) -> None:
        values = [('local', 'v1', 'setting', b'old'), ('local', 'v2', 'setting', b'new'),
                  ('other', 'v1', 'setting', b'other')]
        with closing(connect()) as db:
            with db:
                db.executemany(INSERT, [(*value, len(value[3])) for value in values])
                db.execute("UPDATE plugins SET state = 'disabled' WHERE plugin_id = 'local'")
            self.assertEqual(db.execute(SELECT).fetchall(), values)
            with db:
                db.execute("UPDATE plugins SET active_version = 'v1', previous_version = 'v2' "
                           "WHERE plugin_id = 'local'")
            current = db.execute(
                '''SELECT storage.value_blob FROM plugin_storage AS storage
                   JOIN plugins AS plugin ON storage.plugin_id = plugin.plugin_id
                    AND storage.storage_version = plugin.active_version
                   WHERE plugin.plugin_id = 'local' AND storage.key = 'setting' '''
            ).fetchone()
            self.assertEqual(current, (b'old',))
            with db:
                db.execute("DELETE FROM plugins WHERE plugin_id = 'local'")
            self.assertEqual(db.execute(SELECT).fetchall(), [values[-1]])

    def test_rejected_value_rolls_back_writes_and_slot_update(self) -> None:
        with closing(connect()) as db:
            with db:
                db.execute(INSERT, ('local', 'v2', 'setting', b'new', 3))
            before = db.execute(SELECT).fetchall()
            with self.assertRaises(sqlite3.IntegrityError), db:
                db.execute("UPDATE plugins SET active_version = 'v1' WHERE plugin_id = 'local'")
                db.execute(INSERT, ('local', 'v1', 'first', b'ok', 2))
                db.execute(INSERT, ('local', 'v1', 'second', b'not empty', 0))
            self.assertEqual(db.execute(SELECT).fetchall(), before)
            self.assertEqual(
                db.execute("SELECT active_version FROM plugins WHERE plugin_id = 'local'").fetchone(),
                ('v2',),
            )


if __name__ == '__main__':
    unittest.main()
