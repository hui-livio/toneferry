"""Drive the extracted desktop through AT-SPI inside arch_queue.py's private session."""

from contextlib import closing
import math
from pathlib import Path
import shutil
import signal
import sqlite3
import time
from typing import NamedTuple

from desktop_open import check
from desktop_ui import Atspi, Desktop, children, run

ADD = "Add current track to favorites"
REMOVE = "Remove current track from favorites"


class QueueDesktop(Desktop):
    def checked(self, name, value):
        node = self.control(name, "check box")
        self.wait(lambda: node.get_state_set().contains(Atspi.StateType.CHECKED) == value, name)

    def queue(self, names):
        queue = self.control("Playback queue", "list")
        self.wait(lambda: [row.get_name() for row in children(queue)] == names, str(names))

    def options(self, muted):
        self.checked("Shuffle", True)
        self.control("Repeat one")
        self.checked("Mute", muted)
        self.checked(REMOVE, True)
        check(self.control("Volume percent", "slider").get_current_value() == 38, "lost slider volume")
        self.expect("Shuffle", True)
        self.expect("LoopStatus", "Track")
        self.wait(lambda: math.isclose(self.get("Volume"), 0 if muted else 0.38, abs_tol=1e-6), "effective volume")


class Item(NamedTuple):
    title: str
    item_id: str
    rank: int | None
    track_id: str


class State(NamedTuple):
    current: str
    repeat: str
    shuffle: int
    volume: float
    muted: int
    last_volume: float


class Queue(NamedTuple):
    state: State
    rows: list[Item]
    checkpoint: tuple[str, int] | None
    favorites: list[str]


def snapshot(database):
    # Read one committed revision, including the checkpoint that survives SIGKILL.
    with closing(sqlite3.connect(database.as_uri() + "?mode=ro", uri=True, timeout=1)) as db:
        db.execute("BEGIN")
        state = db.execute("""
            SELECT current_item_id, repeat_mode, shuffle, volume, muted, last_nonzero_volume
            FROM queue_state WHERE queue_id='local'
        """).fetchone()
        rows = db.execute("""
            SELECT t.title, i.item_id, i.shuffle_rank, i.track_id
            FROM queue_items i JOIN tracks t USING(track_id) WHERE i.queue_id='local' ORDER BY i.position
        """).fetchall()
        checkpoint = db.execute("""
            SELECT item_id, position_ms FROM queue_resume_checkpoint WHERE queue_id='local'
        """).fetchone()
        favorites = db.execute("SELECT track_id FROM favorites").fetchall()
        return Queue(State(*state), [Item(*row) for row in rows], checkpoint, [track for track, in favorites])


def saved_queue(database, names):
    queue = snapshot(database)
    state, rows, checkpoint, favorites = queue
    if not checkpoint or [row.title for row in rows] != names:
        return None
    current, repeat, shuffle, volume, muted, last = state
    if (current != rows[1].item_id or checkpoint[0] != current or checkpoint[1] <= 0
            or (repeat, shuffle, muted) != ("one", 1, 1) or favorites != [rows[1].track_id]
            or not all(math.isclose(v, 0.38, abs_tol=1e-6) for v in (volume, last))):
        return None
    check(sorted(row.rank for row in rows) == list(range(len(rows))), "invalid shuffle ranks")
    check(rows[1].rank == 0 and rows[2].rank == 1, "insert did not follow current in shuffle order")
    return queue


def exercise(stack, mode, database, output):
    first, active, tail, insert = [Path.cwd() / (name + ".flac") for name in ("First", "Active", "Tail", "Insert")]
    for path in (first, active, tail, insert):
        shutil.copyfile("/mnt/tone.flac", path)
    titles = [first.name, active.name, insert.name, tail.name]
    names = [first.name, "Current: " + active.name, insert.name, tail.name]
    ui = QueueDesktop(stack, first, active, tail)
    ui.expect("PlaybackStatus", "Playing")
    ui.press("Next")
    ui.wait(lambda: ui.get("Metadata").get("xesam:title") == active.name, "active track")
    start = output.signals
    ui.wait(lambda: ui.get("Position") > 2_400_000 and output.signals > start, "heard position")
    ui.press("Pause")
    ui.expect("PlaybackStatus", "Paused")
    check(ui.control("Volume percent", "slider").set_current_value(38), "cannot set volume")
    ui.wait(lambda: math.isclose(ui.get("Volume"), 0.38, abs_tol=1e-6), "volume before mute")
    ui.press(ADD, "check box")
    ui.checked(REMOVE, True)
    ui.press("Mute", "check box")
    ui.checked("Mute", True)
    ui.press("Repeat off")
    ui.press("Repeat all")
    ui.expect("LoopStatus", "Track")
    ui.press("Shuffle", "check box")
    ui.expect("Shuffle", True)
    ui.press("View queue")
    ui.queue([first.name, "Current: " + active.name, tail.name])
    position = ui.get("Position")
    original = snapshot(database)
    check(ui.track(original.rows[1].item_id), "wrong current item before insert")
    original_order = sorted(original.rows, key=lambda row: row.rank)
    ui.press("Play next…")
    entry = ui.control("File name:", "text")
    check(entry.set_text_contents(str(insert)), "file entry failed")
    ui.press("Open")
    ui.queue(names)
    ui.options(True)
    before = ui.wait(lambda: saved_queue(database, titles), "committed favorite, modes, volume and checkpoint")
    ranked = sorted(before.rows, key=lambda row: row.rank)
    for row, index in zip(original.rows, (0, 1, 3), strict=True):
        check(row._replace(rank=before.rows[index].rank) == before.rows[index], "insert replaced " + row.title)
    check([row.item_id for row in original_order] == [ranked[i].item_id for i in (0, 2, 3)],
          "insert changed relative shuffle order")
    check(ui.track(before.state.current) and ui.get("PlaybackStatus") == "Paused"
          and ui.get("Position") == position, "insert changed playback")
    saved = shutdown(ui, mode, database, titles, before, position)
    muted_bytes, elapsed = resume_queue(stack, database, output, saved, names)
    return {"queue": titles, "shuffle_order": [r.title for r in ranked], "paused_ms": position // 1000,
            "committed_before_exit_ms": before.checkpoint[1], "restored_ms": saved.checkpoint[1],
            "muted_pcm_bytes": muted_bytes, "muted_progress_ms": elapsed // 1000,
            "volume_percent": round(saved.state.volume * 100), "favorite_restored_and_removed": True,
            "unmuted_signal": True}


def shutdown(ui, mode, database, titles, before, position):
    if mode == "kill":
        ui.process.kill()
        check(ui.process.wait(timeout=8) == -signal.SIGKILL, "expected SIGKILL")
    else:
        ui.quit()

    # Quit flushes the last paused position. A killed process can only restore committed progress.
    saved = saved_queue(database, titles)
    check(saved is not None, "incomplete saved queue")
    expected = before.checkpoint if mode == "kill" else (before.state.current, position // 1000)
    check(saved == before._replace(checkpoint=expected), "queue or checkpoint changed during shutdown")
    return saved


def resume_queue(stack, database, output, saved, names):
    resume = saved.checkpoint[1] * 1000
    mark = output.signals
    ui = QueueDesktop(stack)
    ui.expect("PlaybackStatus", "Paused")
    ui.options(True)
    ui.press("View queue")
    ui.queue(names)
    time.sleep(1.2)
    output.silent(mark)
    check(ui.get("PlaybackStatus") == "Paused" and ui.track(saved.state.current)
          and ui.get("Position") == resume and snapshot(database) == saved,
          "restart lost position or persisted queue")

    ui.press("Resume saved playback")
    ui.expect("PlaybackStatus", "Playing")
    offset = output.count
    ui.wait(lambda: ui.get("Position") >= resume + 1_200_000, "muted playback progress")
    elapsed = ui.get("Position") - resume
    muted_bytes = output.count - offset
    output.silent(mark)
    check(ui.track(saved.state.current) and muted_bytes >= 96_000, "insufficient muted PCM on current track")
    ui.press("Mute", "check box")
    ui.wait(lambda: output.signals > mark, "non-silent audio after unmute")
    ui.options(False)
    check(ui.track(saved.state.current), "unmute changed track")
    ui.press(REMOVE, "check box")
    ui.checked(ADD, False)
    ui.wait(lambda: not snapshot(database).favorites, "favorite removed")
    for item in sorted(saved.rows, key=lambda row: row.rank)[1:]:
        ui.press("Next")
        ui.wait(lambda: ui.track(item.item_id), "next saved rank " + item.title)
        ui.expect("PlaybackStatus", "Playing")
        mark = output.signals
        ui.queue(["Current: " + row.title if row == item else row.title for row in saved.rows])
        ui.wait(lambda: ui.get("Position") > 200_000 and output.signals > mark, "next track progress and PCM")
    ui.quit()
    final = snapshot(database)
    check(final.rows == saved.rows and not final.favorites and not final.state.muted
          and final.state.volume == saved.state.volume, "lost queue or volume after next")
    return muted_bytes, elapsed


if __name__ == "__main__":
    run(exercise)
