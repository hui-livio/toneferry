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

namespace
{
bool valid_device_text(std::string_view text)
{
    return !trim_json(text).empty() && !text.contains('\0');
}

Result<std::string> read_output_device(sqlite3* db)
{
    const auto rows{read_settings(db)};
    if (!rows)
        return sqlite_failure(rows.error(), "settings.read");
    const auto route{std::ranges::find(*rows, "device.output", &Settings::key)};
    if (route == rows->end())
        return std::string{};
    if (route->revision < 0 || route->value_json.contains('\0'))
        return failure(ErrorCode::StorageFailure, "settings.output");

    /* en: Count members as well as checking types. Duplicate or contradictory keys must never
       turn a fixed route into an implicit switch to speakers.
       zh_CN: 同时检查成员数量和类型，避免重复或矛盾的键让固定路由意外切换到扬声器。 */
    auto query{prepare(db, "SELECT CASE WHEN type='text' THEN value END,key FROM json_each(?1) WHERE json_valid(?1)",
                       "settings.outputRead")};
    if (!query)
        return std::unexpected{std::move(query.error())};
    auto*       statement{query->get()};
    const auto& json{route->value_json};
    if (const auto code{sqlite3_bind_text64(statement, 1, json.data(), json.size(), SQLITE_TRANSIENT, SQLITE_UTF8)};
        code != SQLITE_OK)
        return sqlite_failure(code, "settings.outputRead");
    std::string mode;
    std::string id;
    std::string name;
    for (auto code{sqlite3_step(statement)}; code != SQLITE_DONE; code = sqlite3_step(statement))
    {
        if (code != SQLITE_ROW)
            return sqlite_failure(code, "settings.outputRead");
        const auto  value{text_column(statement)};
        const auto* key{sqlite3_column_text(statement, 1)};
        if (!key || !valid_device_text(value))
            return failure(ErrorCode::StorageFailure, "settings.output");
        const std::string_view field{reinterpret_cast<const char*>(key),
                                     static_cast<std::size_t>(sqlite3_column_bytes(statement, 1))};
        if (field == "mode" && mode.empty())
            mode = value;
        else if (field == "deviceId" && id.empty())
            id = value;
        else if (field == "displayName" && name.empty())
            name = value;
        else
            return failure(ErrorCode::StorageFailure, "settings.output");
    }
    if ((mode == "followSystemDefault" && id.empty() && name.empty()) ||
        (mode == "fixed" && !id.empty() && !name.empty()))
        return id;
    return failure(ErrorCode::StorageFailure, "settings.output");
}
} /* namespace */

Result<std::string> DatabaseService::load_output_device() const
{
    return transact(impl_->db_, TransactionMode::Read, read_output_device);
}

Result<FontScaleSnapshot> DatabaseService::set_output_device(std::string_view id, std::string_view name,
                                                             std::int64_t expectedRevision)
{
    const bool reset{id.empty() && name.empty()};
    if (expectedRevision < 0 || (!reset && (!valid_device_text(id) || !valid_device_text(name))))
        return failure(ErrorCode::InvalidArgument, "settings.argument");
    return transact(impl_->db_, TransactionMode::Write, [&](sqlite3* db) -> Result<FontScaleSnapshot> {
        auto snapshot{read_font_scale(db)};
        if (!snapshot)
            return snapshot;
        if (snapshot->revision_ != expectedRevision)
            return failure(ErrorCode::Conflict, "settings.conflict");
        if (expectedRevision == std::numeric_limits<std::int64_t>::max())
            return failure(ErrorCode::StorageFailure, "settings.revisionOverflow");
        /* en: Only an explicit reset may replace a corrupt selection. Update the aggregate revision
           under the same write lock as the route.
           zh_CN: 仅显式重置可覆盖损坏的选择。路由和聚合修订号在同一写锁内更新。 */
        if (!reset)
            if (auto current{read_output_device(db)}; !current)
                return std::unexpected{std::move(current.error())};
        ++snapshot->revision_;
        auto saved{write_rows(db, "settings.write", "settings.bind",
                              "INSERT INTO settings(key,value_json,revision,updated_at) VALUES ('device.output',"
                              "CASE WHEN ?1 THEN json_object('mode','followSystemDefault') "
                              "ELSE json_object('mode','fixed','deviceId',?2,'displayName',?3) END,?4,?5) "
                              "ON CONFLICT(key) DO UPDATE SET value_json=excluded.value_json,"
                              "revision=excluded.revision,updated_at=excluded.updated_at",
                              reset, id, name, snapshot->revision_, wall_time_ms())};
        if (!saved)
            return std::unexpected{std::move(saved.error())};
        if (sqlite3_changes(db) != 1)
            return failure(ErrorCode::StorageFailure, "settings.write");
        return snapshot;
    });
}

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

Result<domain::LocalLibrarySnapshot> DatabaseService::load_local_library(RecentPlayView view) const
{
    return transact(impl_->db_, TransactionMode::Read, [view](sqlite3* db) { return read_local_library(db, view); });
}

Result<domain::LocalLibrarySnapshot> DatabaseService::set_local_favorite(domain::TrackId track, bool favorite,
                                                                         RecentPlayView view)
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
        return read_local_library(db, view);
    });
}

Result<domain::LocalLibrarySnapshot>
DatabaseService::set_play_history_enabled(bool enabled, std::int64_t expectedRevision, RecentPlayView view)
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
        return read_local_library(db, view);
    });
}

Result<domain::LocalLibrarySnapshot> DatabaseService::clear_play_history()
{
    return transact(impl_->db_, TransactionMode::Write, [](sqlite3* db) -> Result<domain::LocalLibrarySnapshot> {
        if (auto cleared{execute(db, "DELETE FROM play_history", "library.clear")}; !cleared)
            return std::unexpected{std::move(cleared.error())};
        return read_local_library(db, RecentPlayView::Events);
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
