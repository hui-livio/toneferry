module;

#include <cerrno>
#include <fcntl.h>
#include <linux/fs.h>
#include <sqlite3.h>
#include <stdlib.h>
#include <sys/stat.h>
#include <sys/syscall.h>
#include <unistd.h>

module ToneFerry.Core.Data;

import std;
import ToneFerry.Core.Domain;
import :Connection;
import :Repository;
import :SettingsRows;
import :LocalLibraryRows;

namespace tone_ferry::core::data
{
using namespace database_detail;

Result<FontScaleSnapshot> DatabaseService::load_font_scale() const
{
    return transact(impl_->db_, TransactionMode::Read, read_font_scale);
}

Result<FontScaleSnapshot> DatabaseService::set_font_scale(int percent, std::int64_t expectedRevision)
{
    if (!valid_font_scale(percent) || expectedRevision < 0)
    {
        return failure(ErrorCode::InvalidArgument, "settings.argument");
    }
    return transact(impl_->db_, TransactionMode::Write,
                    [=](sqlite3* db) { return write_font_scale(db, percent, expectedRevision); });
}

Result<FontScaleSnapshot> DatabaseService::set_appearance(domain::AppearancePreferences preferences,
                                                          std::int64_t                  expectedRevision)
{
    const auto theme{static_cast<std::size_t>(preferences.theme_)};
    const auto motion{static_cast<std::size_t>(preferences.motion_)};
    if (expectedRevision < 0 || theme >= kThemes.size() || motion >= kMotion.size())
        return failure(ErrorCode::InvalidArgument, "settings.argument");
    return transact(impl_->db_, TransactionMode::Write, [&](sqlite3* db) -> Result<FontScaleSnapshot> {
        auto previous{read_font_scale(db)};
        if (!previous)
            return previous;
        if (previous->revision_ != expectedRevision)
            return failure(ErrorCode::Conflict, "settings.conflict");
        if (previous->appearance_ == preferences)
            return previous;
        if (expectedRevision == std::numeric_limits<std::int64_t>::max())
            return failure(ErrorCode::StorageFailure, "settings.revisionOverflow");
        const auto revision{expectedRevision + 1};
        const auto now{wall_time_ms()};
        /* en: Check the shared revision under the write lock; all appearance keys commit or roll back together.
           zh_CN: 在写锁内核对共享修订号；所有外观键一起提交或回滚。 */
        for (const auto& [key, json] : {
                 std::pair{kThemeKey,         kThemes[theme]                                                     },
                 std::pair{kMotionKey,        kMotion[motion]                                                    },
                 std::pair{kAccessibilityKey, std::string_view{preferences.accessibilityMode_ ? "true" : "false"}}
        })
        {
            auto saved{write_rows(db, "settings.write", "settings.bind",
                                  "INSERT INTO settings(key,value_json,revision,updated_at) VALUES (?1,?2,?3,?4) "
                                  "ON CONFLICT(key) DO UPDATE SET value_json=excluded.value_json,"
                                  "revision=excluded.revision,updated_at=excluded.updated_at",
                                  key, json, revision, now)};
            if (!saved)
                return std::unexpected(std::move(saved.error()));
            if (sqlite3_changes(db) != 1)
                return failure(ErrorCode::StorageFailure, "settings.write");
        }
        return FontScaleSnapshot{previous->percent_, revision, preferences};
    });
}

Result<std::int32_t> DatabaseService::load_lyrics_offset(domain::TrackId track) const
{
    auto rows{read_lyrics_offset_rows(impl_->db_.get(), track.value().to_string())};
    if (!rows)
        return sqlite_failure(rows.error(), "lyrics.readOffset");
    if (rows->empty())
        return failure(ErrorCode::NotFound, "lyrics.trackMissing");
    const auto value{std::get<0>(rows->front())};
    if (rows->size() != 1 || value < -domain::kMaxLyricsOffsetMs || value > domain::kMaxLyricsOffsetMs)
        return failure(ErrorCode::StorageFailure, "lyrics.invalidStoredOffset");
    return static_cast<std::int32_t>(value);
}

Result<void> DatabaseService::set_lyrics_offset(domain::TrackId track, std::int32_t offsetMs)
{
    if (offsetMs < -domain::kMaxLyricsOffsetMs || offsetMs > domain::kMaxLyricsOffsetMs)
        return failure(ErrorCode::InvalidArgument, "lyrics.offsetRange");
    return transact(impl_->db_, TransactionMode::Write, [&](sqlite3* db) -> Result<void> {
        /* en: The SELECT distinguishes an unknown track from a write failure inside the same transaction.
           zh_CN: 在同一事务内用 SELECT 区分未知曲目和写入失败。 */
        if (auto saved{write_rows(db, "lyrics.writeOffset", "lyrics.bindOffset",
                                  "INSERT INTO lyrics_offsets(track_id,offset_ms,updated_at) "
                                  "SELECT track_id,?2,?3 FROM tracks WHERE track_id=?1 "
                                  "ON CONFLICT(track_id) DO UPDATE SET offset_ms=excluded.offset_ms,"
                                  "updated_at=excluded.updated_at",
                                  track.value().to_string(), offsetMs, wall_time_ms())};
            !saved)
            return saved;
        if (sqlite3_changes(db) != 1)
            return failure(ErrorCode::NotFound, "lyrics.trackMissing");
        return {};
    });
}

Result<domain::LocalLibrarySnapshot> DatabaseService::load_local_library() const
{
    return transact(impl_->db_, TransactionMode::Read, read_local_library);
}

Result<domain::LocalLibrarySnapshot> DatabaseService::set_local_favorite(domain::TrackId track, bool favorite)
{
    return transact(impl_->db_, TransactionMode::Write, [&](sqlite3* db) -> Result<domain::LocalLibrarySnapshot> {
        const auto id{track.value().to_string()};
        auto written{favorite ? write_rows(db, "library.favorite", "library.bind",
                                           "INSERT INTO favorites(track_id,created_at,updated_at) VALUES(?1,?2,?2) "
                                           "ON CONFLICT(track_id) DO NOTHING",
                                           id, wall_time_ms())
                              : write_rows(db, "library.favorite", "library.bind",
                                           "DELETE FROM favorites WHERE track_id=?1", id)};
        if (!written)
            return std::unexpected{std::move(written.error())};
        return read_local_library(db);
    });
}

Result<domain::LocalLibrarySnapshot> DatabaseService::set_play_history_enabled(bool         enabled,
                                                                               std::int64_t expectedRevision)
{
    return transact(impl_->db_, TransactionMode::Write, [&](sqlite3* db) -> Result<domain::LocalLibrarySnapshot> {
        const auto settings{read_play_history_setting(db)};
        if (!settings)
            return std::unexpected{settings.error()};
        if (settings->second != expectedRevision)
            return failure(ErrorCode::Conflict, "settings.conflict");
        if (settings->first != enabled)
        {
            if (expectedRevision == std::numeric_limits<std::int64_t>::max())
                return failure(ErrorCode::StorageFailure, "settings.revisionOverflow");
            auto written{
                write_rows(db, "settings.playHistory", "settings.bind",
                           "INSERT INTO settings(key,value_json,revision,updated_at) VALUES(?1,?2,?3,?4) "
                           "ON CONFLICT(key) DO UPDATE SET value_json=excluded.value_json,revision=excluded.revision,"
                           "updated_at=excluded.updated_at",
                           kRecordPlayHistoryKey, enabled ? "true" : "false", expectedRevision + 1, wall_time_ms())};
            if (!written)
                return std::unexpected{std::move(written.error())};
        }
        return read_local_library(db);
    });
}

Result<domain::LocalLibrarySnapshot> DatabaseService::clear_play_history()
{
    return transact(impl_->db_, TransactionMode::Write, [](sqlite3* db) -> Result<domain::LocalLibrarySnapshot> {
        if (auto cleared{execute(db, "DELETE FROM play_history", "library.clear")}; !cleared)
            return std::unexpected{std::move(cleared.error())};
        return read_local_library(db);
    });
}

Result<void> DatabaseService::record_local_play(domain::PlaybackSessionId session, domain::TrackId track,
                                                domain::SourceId source)
{
    return transact(impl_->db_, TransactionMode::Write, [&](sqlite3* db) -> Result<void> {
        const auto settings{read_play_history_setting(db)};
        if (!settings)
            return std::unexpected{settings.error()};
        if (!settings->first)
            return {};
        /* en: A queued play can follow a rolled-back selection. Record only the committed source/track pair.
         * The start receipt has no end or consumption metrics.
         * zh_CN: 播放记录任务可能排在已回滚的选件之后，仅记录已提交的来源与曲目组合。起播回执不含曲终或消费指标。 */
        auto recorded{write_rows(db, "library.record", "library.bind",
                                 "INSERT INTO play_history(history_id,track_id,source_id,started_at,listened_ms,"
                                 "completion,result) SELECT ?1,track_id,source_id,?4,0,0,'started' FROM track_sources "
                                 "WHERE track_id=?2 AND source_id=?3 AND account_id IS NULL "
                                 "ON CONFLICT(history_id) DO NOTHING",
                                 session.value().to_string(), track.value().to_string(), source.value().to_string(),
                                 wall_time_ms())};
        if (!recorded || sqlite3_changes(db) == 0)
            return recorded;
        return execute(db,
                       "DELETE FROM play_history WHERE rowid IN(SELECT rowid FROM play_history "
                       "ORDER BY started_at DESC,rowid DESC LIMIT -1 OFFSET 10000)",
                       "library.prune");
    });
}

} /* namespace tone_ferry::core::data */
