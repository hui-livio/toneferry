"""DB-15: exercise queue checkpoints in the initial and illustrative legacy migrations."""

from contextlib import closing
from pathlib import Path
import re
import sqlite3
import tempfile
import unittest


ROOT = Path(__file__).resolve().parents[2]
DOC = (ROOT / 'docs/12-数据访问与持久化详细设计.md').read_text(encoding='utf-8')
DDL = (ROOT / 'src/core/data/migrations/0001_initial.sql').read_text(encoding='utf-8')
BLOCKS = re.findall(r'^```sql\n(.*?)\n```$', DOC, re.M | re.S)


def sql_starting_with(prefix):
    (sql,) = (block for block in BLOCKS if block.startswith(prefix))
    return sql


QUEUE = sql_starting_with('CREATE TABLE queue_items (')
CHECKPOINT = 'CREATE TABLE queue_resume_checkpoint ('
SAVE = '''INSERT INTO queue_resume_checkpoint
    (queue_id, item_id, track_id, source_id, variant_id, media_version_id, extent, preview_end_ms, position_ms)
    VALUES ('q', ?, 't', 's', 'tier', ?, ?, ?, ?)'''
READ = '''SELECT item_id, track_id, source_id, variant_id, media_version_id, extent, preview_end_ms, position_ms
    FROM queue_resume_checkpoint WHERE queue_id = 'q' '''


def connect(path):
    db = sqlite3.connect(path)
    db.execute('PRAGMA foreign_keys = ON')
    return db


def seed(db):
    db.execute("INSERT INTO tracks(track_id,title,version_json,created_at,updated_at) VALUES ('t','song','{}',0,0)")
    db.execute("INSERT INTO track_sources VALUES ('s','t','provider',NULL,'asset','{}','{}','{}','available',0,0)")
    db.execute("INSERT INTO queue_state(queue_id,repeat_mode,shuffle,volume,muted,updated_at) VALUES ('q','off',0,1,0,0)")
    db.executemany("INSERT INTO queue_items(item_id,queue_id,track_id,origin,position,added_at) "
                   "VALUES (?, 'q', 't', 'search', ?, 0)", [('i', 0), ('next', 1)])
    db.execute("UPDATE queue_state SET current_item_id = 'i' WHERE queue_id = 'q'")
    db.commit()


class ResumeSchemaTest(unittest.TestCase):
    def test_initial_migration_matches_the_documented_schema(self):
        model = DOC.split('### 数据模型', 1)[1].split('### Repository 接口', 1)[0]
        definition = '\n'.join(re.findall(r'^```sql\n(.*?)\n```$', model, re.M | re.S))
        query = 'SELECT name, sql FROM sqlite_schema ORDER BY name'
        with closing(connect(':memory:')) as documented, closing(connect(':memory:')) as executable:
            documented.executescript(definition)
            executable.executescript(DDL)
            self.assertEqual(executable.execute(query).fetchall(), documented.execute(query).fetchall())

    def test_initial_migration_requires_keys_and_integer_state(self):
        with closing(connect(':memory:')) as db:
            db.executescript(DDL)
            seed(db)
            invalid = [
                ('INSERT INTO settings VALUES (NULL, ?, 0, 0)', ('true',)),
                ('INSERT INTO favorites VALUES (NULL, 0, 0)', ()),
                ('UPDATE queue_state SET revision = ?', (-1,)),
                ('UPDATE queue_state SET revision = ?', (0.5,)),
                ("INSERT INTO lyrics_offsets VALUES ('t', ?, 0)", (0.5,)),
            ]
            for sql, params in invalid:
                with self.subTest(sql=sql, params=params):
                    with self.assertRaises(sqlite3.IntegrityError), db:
                        db.execute(sql, params)
            for offset in (-10000, 10000):
                db.execute("REPLACE INTO lyrics_offsets VALUES ('t', ?, 0)", (offset,))
            self.assertEqual(db.execute('SELECT revision FROM queue_state').fetchone(), (0,))

    def test_private_source_requires_an_account_from_its_provider(self):
        with closing(connect(':memory:')) as db:
            db.executescript(DDL)
            seed(db)
            db.execute("INSERT INTO accounts VALUES ('a','provider',NULL,NULL,'{}','active',0,NULL,'{}',0,0,0)")
            db.commit()
            insert = "INSERT INTO track_sources VALUES ('private','t',?,'a','asset','{}','{}','{}','available',0,0)"
            with self.assertRaises(sqlite3.IntegrityError), db:
                db.execute(insert, ('other-provider',))
            db.execute(insert, ('provider',))
            db.execute("DELETE FROM accounts WHERE account_id = 'a'")
            self.assertEqual(db.execute('SELECT source_id FROM track_sources').fetchall(), [('s',)])

    def test_round_trip_and_lifetime(self):
        with tempfile.TemporaryDirectory() as directory:
            path = Path(directory) / 'queue.db'
            with closing(connect(path)) as db:
                db.executescript(DDL)
                seed(db)
            for edition, version, end in [('full', 'recording', None), ('preview', 'clip', 30000)]:
                with closing(connect(path)) as db, db:
                    db.execute('DELETE FROM queue_resume_checkpoint')
                    db.execute(SAVE, ('i', version, edition, end, 8000))
                with closing(connect(path)) as db:
                    self.assertEqual(db.execute(READ).fetchone(), ('i', 't', 's', 'tier', version, edition, end, 8000))
            with closing(connect(path)) as db:
                for item, version, extent, end, ms in [('next', 'x', 'full', None, 8000),
                                                       ('i', None, 'full', None, 8000),
                                                       ('i', 'x', 'unknown', None, 8000),
                                                       ('i', 'x', 'preview', None, 8000),
                                                       ('i', 'x', 'preview', 30000, 30001)]:
                    with self.subTest(item=item, version=version, extent=extent, end=end, ms=ms):
                        with self.assertRaises(sqlite3.IntegrityError), db:
                            db.execute('DELETE FROM queue_resume_checkpoint')
                            db.execute(SAVE, (item, version, extent, end, ms))
                        self.assertEqual(db.execute(READ).fetchone()[4], 'clip')  # whole transaction rolled back
                with self.assertRaises(sqlite3.IntegrityError), db:
                    db.execute("UPDATE queue_state SET current_item_id = 'next' WHERE queue_id = 'q'")
                db.execute("DELETE FROM track_sources WHERE source_id = 's'")
                self.assertIsNone(db.execute(READ).fetchone())
                self.assertEqual(db.execute('SELECT current_item_id FROM queue_state').fetchone(), ('i',))

    def test_unidentified_legacy_offset_is_not_migrated(self):
        old, _, definition = QUEUE.partition(CHECKPOINT)
        old = old.replace(',\n    UNIQUE (queue_id, current_item_id)',
                          ',\n    current_position_ms INTEGER NOT NULL DEFAULT 0 CHECK (current_position_ms >= 0)')
        with closing(connect(':memory:')) as db:
            db.executescript(sql_starting_with('CREATE TABLE accounts ('))
            db.executescript(sql_starting_with('CREATE TABLE tracks ('))
            db.executescript(old)
            seed(db)
            db.execute("UPDATE queue_state SET current_position_ms = 8000, volume = 0.75 WHERE queue_id = 'q'")
            db.commit()
            db.executescript('BEGIN;\n' + sql_starting_with('CREATE UNIQUE INDEX queue_state_current_uq') + '\n'
                             + CHECKPOINT + definition + '\nCOMMIT;')
            self.assertIsNone(db.execute(READ).fetchone())
            self.assertEqual(db.execute('SELECT current_item_id, current_position_ms, volume FROM queue_state').fetchone(),
                             ('i', 0, 0.75))
            self.assertEqual(db.execute('PRAGMA foreign_key_check').fetchall(), [])


if __name__ == '__main__':
    unittest.main()
