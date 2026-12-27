module;

#include <cerrno>
#include <fcntl.h>
#include <linux/fs.h>
#include <sqlite3.h>
#include <stdlib.h>
#include <sys/stat.h>
#include <sys/syscall.h>
#include <unistd.h>

module ToneFerry.Core.Data:Repository;

import std;
import ToneFerry.Core.Domain;
import :Api;
import :Connection;
import :SettingsRows;
import :PluginStorageRows;
import :LocalQueueRows;
import :LocalAssetRows;
import :LocalLibraryRows;

namespace tone_ferry::core::data
{
namespace database_detail
{

constexpr char                            kFontScaleKey[]{"appearance.fontScale"};
constexpr char                            kThemeKey[]{"appearance.theme"};
constexpr char                            kAccessibilityKey[]{"appearance.accessibilityMode"};
constexpr char                            kMotionKey[]{"appearance.reduceMotion"};
constexpr std::array<std::string_view, 4> kThemes{R"("system")", R"("light")", R"("dark")", R"("highContrast")"};
constexpr std::array<std::string_view, 3> kMotion{R"("system")", R"("on")", R"("off")"};

std::string_view trim_json(std::string_view json)
{
    constexpr std::string_view kWhitespace{" \t\r\n"};
    const auto                 first{json.find_first_not_of(kWhitespace)};
    return first == json.npos ? std::string_view{} : json.substr(first, json.find_last_not_of(kWhitespace) - first + 1);
}

template <typename Choice, std::size_t N>
bool decode_setting(std::string_view token, const std::array<std::string_view, N>& choices, Choice& value)
{
    const auto found{std::ranges::find(choices, token)};
    if (found == choices.end())
        return false;
    value = static_cast<Choice>(found - choices.begin());
    return true;
}

constexpr char kRecordPlayHistoryKey[]{"privacy.recordPlayHistory"};

bool valid_font_scale(int percent)
{
    return percent >= 100 && percent <= 200 && percent % 25 == 0;
}

Result<FontScaleSnapshot> read_font_scale(sqlite3* db)
{
    const auto rows{read_settings(db)};
    if (!rows)
    {
        return sqlite_failure(rows.error(), "settings.read");
    }
    FontScaleSnapshot snapshot{};
    for (const auto& row : *rows)
    {
        if (row.revision < 0)
        {
            return failure(ErrorCode::StorageFailure, "settings.revision");
        }
        snapshot.revision_ = std::max(snapshot.revision_, row.revision);
        const auto token{trim_json(row.value_json)};
        if (row.key == kThemeKey && !decode_setting(token, kThemes, snapshot.appearance_.theme_))
            return failure(ErrorCode::StorageFailure, "settings.theme");
        if (row.key == kMotionKey && !decode_setting(token, kMotion, snapshot.appearance_.motion_))
            return failure(ErrorCode::StorageFailure, "settings.reduceMotion");
        if (row.key == kAccessibilityKey)
        {
            if (token != "true" && token != "false")
                return failure(ErrorCode::StorageFailure, "settings.accessibilityMode");
            snapshot.appearance_.accessibilityMode_ = token == "true";
        }
        if (row.key != kFontScaleKey)
            continue;
        /* en: Only the supported integer JSON tokens are valid; never coerce strings or fractional values.
           zh_CN: 只接受受支持的 JSON 整数字面量，不转换字符串或小数。 */
        if (token.size() != 3)
            return failure(ErrorCode::StorageFailure, "settings.fontScale");
        const auto end{token.data() + token.size()};
        const auto parsed{std::from_chars(token.data(), end, snapshot.percent_)};
        if (parsed.ec != std::errc{} || parsed.ptr != end || !valid_font_scale(snapshot.percent_))
        {
            return failure(ErrorCode::StorageFailure, "settings.fontScale");
        }
    }
    return snapshot;
}

Result<FontScaleSnapshot> write_font_scale(sqlite3* db, int percent, std::int64_t expectedRevision)
{
    auto previous{read_font_scale(db)};
    if (!previous)
    {
        return previous;
    }
    if (previous->revision_ != expectedRevision)
    {
        return failure(ErrorCode::Conflict, "settings.conflict");
    }
    if (expectedRevision == std::numeric_limits<std::int64_t>::max())
    {
        return failure(ErrorCode::StorageFailure, "settings.revisionOverflow");
    }
    auto statement{prepare(db,
                           "INSERT INTO settings(key,value_json,revision,updated_at) VALUES (?1,?2,?3,?4) "
                           "ON CONFLICT(key) DO UPDATE SET value_json=excluded.value_json, "
                           "revision=excluded.revision, updated_at=excluded.updated_at",
                           "settings.write")};
    if (!statement)
    {
        return std::unexpected{std::move(statement.error())};
    }
    const auto next{expectedRevision + 1};
    const auto json{std::to_string(percent)};
    const auto now{
        std::chrono::floor<std::chrono::milliseconds>(std::chrono::system_clock::now()).time_since_epoch().count()};
    auto* row{statement->get()};
    for (const auto code : {sqlite3_bind_text(row, 1, kFontScaleKey, -1, SQLITE_STATIC),
                            sqlite3_bind_text64(row, 2, json.data(), json.size(), SQLITE_TRANSIENT, SQLITE_UTF8),
                            sqlite3_bind_int64(row, 3, next), sqlite3_bind_int64(row, 4, now)})
    {
        if (code != SQLITE_OK)
        {
            return sqlite_failure(code, "settings.bind");
        }
    }
    if (const auto code{sqlite3_step(row)}; code != SQLITE_DONE)
    {
        return sqlite_failure(code, "settings.write");
    }
    if (sqlite3_changes(db) != 1)
    {
        return failure(ErrorCode::StorageFailure, "settings.write");
    }
    return FontScaleSnapshot{percent, next, previous->appearance_};
}

std::unexpected<domain::ServiceError> storage_quota_exceeded()
{
    auto error{failure(ErrorCode::StorageFailure, "plugin.storage_quota_exceeded")};
    error.error().safeDetails_.emplace("reason", "StorageQuotaExceeded");
    return error;
}

Result<std::vector<StorageProjection>> checked_storage(sqlite3* db, const PluginStorageScope& scope,
                                                       std::optional<std::string_view> key = std::nullopt)
{
    if (!scope.quotaBytes_ || !scope.maxKeys_)
    {
        return failure(ErrorCode::Forbidden, "plugin.storage_permission_missing");
    }
    if (scope.plugin_.value().empty() || scope.version_.empty())
    {
        return failure(ErrorCode::InvalidArgument, "plugin.storage_scope");
    }
    auto rows{read_plugin_storage_rows(db, scope.plugin_.value(), scope.version_, key, scope.maxKeys_)};
    if (!rows)
    {
        return sqlite_failure(rows.error(), "plugin.storage_read");
    }
    if (rows->empty())
    {
        return failure(ErrorCode::Forbidden, "plugin.storage_not_active");
    }
    if (rows->size() > scope.maxKeys_)
    {
        return storage_quota_exceeded();
    }
    std::uint64_t remaining{scope.quotaBytes_};
    for (const auto& row : *rows)
    {
        const auto size{static_cast<std::uint64_t>(std::get<1>(row))};
        if (size > remaining)
        {
            return storage_quota_exceeded();
        }
        remaining -= size;
    }
    return std::move(*rows);
}

Result<void> change_storage(sqlite3* db, const PluginStorageScope& scope, const PluginStorageChange& change,
                            bool existed)
{
    const auto& value{change.value_};
    if (value && value->size() > kPluginValueLimit)
    {
        return storage_quota_exceeded();
    }
    constexpr auto kSet{"INSERT INTO plugin_storage(plugin_id,storage_version,key,value_blob,value_size,updated_at) "
                        "VALUES (?1,?2,?3,?4,?5,?6) ON CONFLICT(plugin_id,storage_version,key) DO UPDATE SET "
                        "value_blob=excluded.value_blob,value_size=excluded.value_size,updated_at=excluded.updated_at"};
    constexpr auto kRemove{"DELETE FROM plugin_storage WHERE plugin_id=?1 AND storage_version=?2 AND key=?3"};
    auto           statement{prepare(db, value ? kSet : kRemove, "plugin.storage_write")};
    if (!statement)
    {
        return std::unexpected{std::move(statement.error())};
    }
    auto* row{statement->get()};
    int   index{};
    for (const auto* field : {&scope.plugin_.value(), &scope.version_, &change.key_})
    {
        const auto code{sqlite3_bind_text64(row, ++index, field->data(), field->size(), SQLITE_TRANSIENT, SQLITE_UTF8)};
        if (code != SQLITE_OK)
            return sqlite_failure(code, "plugin.storage_bind");
    }
    if (value)
    {
        /* en: A null pointer binds SQL NULL rather than a zero-length BLOB. Empty values are not deletes.
           zh_CN: 空指针会绑定 SQL NULL 而不是零长 BLOB；空值不表示删除。 */
        const auto now{
            std::chrono::floor<std::chrono::milliseconds>(std::chrono::system_clock::now()).time_since_epoch().count()};
        for (const auto code :
             {value->empty() ? sqlite3_bind_zeroblob(row, 4, 0)
                             : sqlite3_bind_blob64(row, 4, value->data(), value->size(), SQLITE_TRANSIENT),
              sqlite3_bind_int64(row, 5, static_cast<std::int64_t>(value->size())), sqlite3_bind_int64(row, 6, now)})
        {
            if (code != SQLITE_OK)
                return sqlite_failure(code, "plugin.storage_bind");
        }
    }
    const auto code{sqlite3_step(row)};
    if (code != SQLITE_DONE)
        return sqlite_failure(code, "plugin.storage_write");
    if (sqlite3_changes(db) != (value || existed ? 1 : 0))
        return failure(ErrorCode::StorageFailure, "plugin.storage_write");
    return {};
}

struct QueueRead
{
    LocalQueueSnapshot snapshot_;
    bool               protectedState_{};
};

std::optional<LocalQueueCheckpoint> decode_checkpoint(const CheckpointRow& row)
{
    const auto canonical_uuid{[](const std::optional<std::string>& text) -> std::optional<domain::Uuid> {
        const auto id{text ? domain::Uuid::parse(*text) : std::nullopt};
        return id && id->to_string() == *text ? id : std::nullopt;
    }};
    const auto source{canonical_uuid(row.source_)};
    const auto version{canonical_uuid(row.version_)};
    const auto variant{canonical_uuid(row.variant_)};
    if (!source || !version || (row.variant_ && !variant))
        return std::nullopt;
    const domain::MediaEdition edition{
        .variant_      = variant.transform([](auto id) { return domain::VariantId{id}; }),
        .extent_       = row.previewEndMs_ ? domain::MediaExtent::Preview : domain::MediaExtent::FullTrack,
        .version_      = domain::MediaVersionId{*version},
        .previewEndMs_ = row.previewEndMs_,
    };
    return LocalQueueCheckpoint{domain::SourceId{*source}, edition, row.positionMs_};
}

Result<QueueRead> read_local_queue(sqlite3* db)
{
    const auto rows{read_local_queue_rows(db)};
    if (!rows)
        return sqlite_failure(rows.error(), "queue.read");
    QueueRead queue;
    if (rows->empty())
        return queue;
    auto& snapshot{queue.snapshot_};
    const auto& [revision, current, firstItem, firstTrack, firstPosition, protectedState, firstCheckpoint,
                 firstSelection, firstUnavailable, firstTitle, options, firstRank]{rows->front()};
    if (revision < 0)
        return failure(ErrorCode::StorageFailure, "queue.invalidSnapshot");
    snapshot.options_     = options;
    snapshot.revision_    = static_cast<domain::AggregateRevision>(revision);
    queue.protectedState_ = protectedState;
    if (current)
    {
        const auto id{domain::Uuid::parse(*current)};
        if (!id || id->to_string() != *current)
            return failure(ErrorCode::StorageFailure, "queue.invalidSnapshot");
        snapshot.current_.emplace(*id);
    }
    if (!firstItem && !firstTrack && !firstPosition && rows->size() == 1 && !current)
        return queue;
    snapshot.items_.reserve(rows->size());
    std::set<std::string_view> ids;
    std::set<std::int64_t>     ranks;
    for (const auto& [rowRevision, rowCurrent, item, track, position, rowProtected, checkpoint, selection, unavailable,
                      title, rowOptions, rank] : *rows)
    {
        const auto itemId{item ? domain::Uuid::parse(*item) : std::nullopt};
        const auto trackId{track ? domain::Uuid::parse(*track) : std::nullopt};
        if (!itemId || itemId->to_string() != *item || !trackId || trackId->to_string() != *track || !position ||
            !std::cmp_equal(*position, snapshot.items_.size()) || !ids.insert(*item).second)
            return failure(ErrorCode::StorageFailure, "queue.invalidSnapshot");
        if (rank.has_value() != options.shuffle_ || (rank && (*rank < 0 || !ranks.insert(*rank).second)))
            return failure(ErrorCode::StorageFailure, "queue.invalidShuffleOrder");
        std::optional<LocalQueueSelection> selected;
        if (selection)
        {
            const auto& [source, provider, stableId]{*selection};
            const auto sourceId{source ? domain::Uuid::parse(*source) : std::nullopt};
            if (sourceId && sourceId->to_string() == *source && provider && !provider->empty() && stableId &&
                !stableId->empty())
                selected.emplace(domain::SourceId{*sourceId}, domain::ProviderId{*provider}, *stableId);
        }
        snapshot.items_.push_back(
            {domain::QueueItemId{*itemId}, domain::TrackId{*trackId}, selected, unavailable, title.value_or(""), rank});
        if (snapshot.current_ == snapshot.items_.back().id_)
            snapshot.selection_ = selected;
        if (checkpoint)
            snapshot.checkpoint_ = decode_checkpoint(*checkpoint);
    }
    if (snapshot.current_ &&
        std::ranges::find(snapshot.items_, *snapshot.current_, &LocalQueueItem::id_) == snapshot.items_.end())
        return failure(ErrorCode::StorageFailure, "queue.invalidSnapshot");
    return queue;
}

Result<void> write_rows(sqlite3* db, const char* message, const char* bindError, const char* sql, const auto&... bind)
{
    auto statement{prepare(db, sql, message)};
    if (!statement)
        return std::unexpected{std::move(statement.error())};
    auto*                       row{statement->get()};
    int                         index{};
    [[maybe_unused]] const auto bindField{[&](const auto& value) {
        ++index;
        if constexpr (std::convertible_to<decltype(value), std::string_view>)
        {
            const std::string_view text{value};
            return sqlite3_bind_text64(row, index, text.data(), text.size(), SQLITE_TRANSIENT, SQLITE_UTF8);
        }
        else if constexpr (std::floating_point<std::remove_cvref_t<decltype(value)>>)
            return sqlite3_bind_double(row, index, value);
        else
            return sqlite3_bind_int64(row, index, value);
    }};
    for (const auto code : {bindField(bind)...})
        if (code != SQLITE_OK)
            return sqlite_failure(code, bindError);
    const auto code{sqlite3_step(row)};
    return code == SQLITE_DONE ? Result<void>{} : sqlite_failure(code, message);
}

Result<void> write_queue_rows(sqlite3* db, const char* sql, const auto&... bind)
{
    return write_rows(db, "queue.write", "queue.bind", sql, bind...);
}

Result<void> edit_local_queue(sqlite3* db, const char* sql, const auto&... bind)
{
    return write_queue_rows(db, sql, std::string_view{kLocalQueueId}, bind...);
}

Result<std::pair<bool, std::int64_t>> read_play_history_setting(sqlite3* db)
{
    auto rows{read_settings(db)};
    if (!rows)
        return sqlite_failure(rows.error(), "settings.read");
    bool         enabled{true};
    std::int64_t revision{};
    for (const auto& row : *rows)
    {
        if (row.revision < 0)
            return failure(ErrorCode::StorageFailure, "settings.revision");
        revision = std::max(revision, row.revision);
        if (row.key != kRecordPlayHistoryKey)
            continue;
        const std::string_view     json{row.value_json};
        constexpr std::string_view kWhitespace{" \t\r\n"};
        const auto                 first{json.find_first_not_of(kWhitespace)};
        if (first == json.npos)
            return failure(ErrorCode::StorageFailure, "settings.playHistory");
        const auto token{json.substr(first, json.find_last_not_of(kWhitespace) - first + 1)};
        if (token != "true" && token != "false")
            return failure(ErrorCode::StorageFailure, "settings.playHistory");
        enabled = token == "true";
    }
    return std::pair{enabled, revision};
}

Result<domain::LocalLibrarySnapshot> read_local_library(sqlite3* db, RecentPlayView view)
{
    const auto settings{read_play_history_setting(db)};
    if (!settings)
        return std::unexpected{settings.error()};
    domain::LocalLibrarySnapshot snapshot{.recordPlayHistory_ = settings->first,
                                          .settingsRevision_  = settings->second,
                                          .favorites_         = {},
                                          .recentPlays_       = {}};
    for (auto* entries : {&snapshot.favorites_, &snapshot.recentPlays_})
    {
        auto rows{entries == &snapshot.favorites_ ? read_favorites(db) : read_recent_plays(db, view)};
        if (!rows)
            return sqlite_failure(rows.error(), "library.read");
        entries->reserve(rows->size());
        for (auto& [id, title] : *rows)
        {
            const auto track{domain::Uuid::parse(id)};
            if (!track || track->to_string() != id)
                return failure(ErrorCode::StorageFailure, "library.trackId");
            entries->push_back({domain::TrackId{*track}, std::move(title)});
        }
    }
    return snapshot;
}

auto wall_time_ms()
{
    return std::chrono::floor<std::chrono::milliseconds>(std::chrono::system_clock::now()).time_since_epoch().count();
}

Result<void> check_queue_write(domain::SteadyTimePoint deadline, const domain::CancellationView& cancellation)
{
    if (cancellation.is_cancelled())
        return failure(ErrorCode::Cancelled, "queue.writeCancelled");
    if (domain::SteadyTimePoint::clock::now() >= deadline)
        return failure(ErrorCode::DeadlineExceeded, "queue.writeDeadline");
    return {};
}

Result<local_assets> owned_local_asset(sqlite3* db, const std::string& id, const domain::ProviderId& owner)
{
    auto result{read_local_asset_row(db, id)};
    if (!result)
        return sqlite_failure(result.error(), "local_media.asset_read_failed");
    if (!*result)
        return failure(ErrorCode::NotFound, "local_media.asset_not_found");
    auto& row{**result};
    if (row.provider_id != owner.value())
        return failure(ErrorCode::Forbidden, "local_media.asset_forbidden");
    if (row.authorization_state != "staged" && row.authorization_state != "active" &&
        row.authorization_state != "revoked_pending" && row.authorization_state != "revoked")
        return failure(ErrorCode::StorageFailure, "local_media.asset_state_invalid");
    return std::move(row);
}

bool is_revoked(const local_assets& asset)
{
    return asset.authorization_state == "revoked_pending" || asset.authorization_state == "revoked";
}

Result<void> write_local_asset(sqlite3* db, const char* sql, const auto&... fields)
{
    auto statement{prepare(db, sql, "local_media.asset_write_failed")};
    if (!statement)
        return std::unexpected{std::move(statement.error())};
    auto*      row{statement->get()};
    int        index{};
    const auto bind{[&](const auto& field) {
        ++index;
        if constexpr (std::same_as<std::decay_t<decltype(field)>, std::string>)
            return sqlite3_bind_text64(row, index, field.data(), field.size(), SQLITE_TRANSIENT, SQLITE_UTF8);
        else
            return sqlite3_bind_int64(row, index, field);
    }};
    for (const auto code : {bind(fields)...})
        if (code != SQLITE_OK)
            return sqlite_failure(code, "local_media.asset_bind_failed");
    const auto code{sqlite3_step(row)};
    if (code != SQLITE_DONE)
        return sqlite_failure(code, "local_media.asset_write_failed");
    if (sqlite3_changes(db) != 1)
        return failure(ErrorCode::StorageFailure, "local_media.asset_write_failed");
    return {};
}

enum class TransactionMode
{
    Read,
    Write,
    ActivateAuthorization
};

template <typename Operation>
auto transact(Database& db, TransactionMode mode, Operation operation) -> std::invoke_result_t<Operation, sqlite3*>
{
    if (!db)
    {
        return failure(ErrorCode::StorageFailure, "database.unusable");
    }
    /* en: The write lock precedes the aggregate read, so two writers cannot both pass the same CAS.
       zh_CN: 先取得写锁再读取聚合，两个写者不可能同时通过同一次修订号比较。 */
    if (auto begun{execute(db.get(), mode == TransactionMode::Read ? "BEGIN" : "BEGIN IMMEDIATE", "database.begin")};
        !begun)
    {
        return std::unexpected{std::move(begun.error())};
    }

    struct RollbackIfActive
    {
        Database& db_;

        ~RollbackIfActive()
        {
            /* en: COMMIT failure may leave the transaction open. If rollback cannot end it, retire the connection.
               zh_CN: 提交失败后事务可能仍活动。若回滚也无法结束事务，停用该连接。 */
            if (!sqlite3_get_autocommit(db_.get()))
            {
                sqlite3_exec(db_.get(), "ROLLBACK", nullptr, nullptr, nullptr);
                if (!sqlite3_get_autocommit(db_.get()))
                {
                    db_.reset();
                }
            }
        }
    } guard{db};

    auto result{operation(db.get())};
    if (result)
    {
        if (auto committed{execute(db.get(), "COMMIT", "database.commit")}; !committed)
        {
            /* en: Do not discard a staged record when activation may already have committed.
             * zh_CN: 若激活可能已提交，不将该记录当作暂存授权删除。 */
            if (mode == TransactionMode::ActivateAuthorization)
                return failure(ErrorCode::OutcomeUnknown, "local_media.authorization_commit_unconfirmed");
            return std::unexpected{std::move(committed.error())};
        }
    }
    return result;
}

Result<std::optional<std::int64_t>> dangling_current_revision(sqlite3* db)
{
    auto statement{prepare(db,
                           "SELECT q.revision FROM queue_state q WHERE q.queue_id=?1 AND q.current_item_id IS NOT NULL "
                           "AND NOT EXISTS(SELECT 1 FROM queue_items i WHERE i.queue_id=q.queue_id "
                           "AND i.item_id=q.current_item_id)",
                           "queue.currentRead")};
    if (!statement)
        return std::unexpected{std::move(statement.error())};
    auto* row{statement->get()};
    if (const auto code{sqlite3_bind_text(row, 1, kLocalQueueId, -1, SQLITE_STATIC)}; code != SQLITE_OK)
        return sqlite_failure(code, "queue.currentRead");
    const auto code{sqlite3_step(row)};
    if (code == SQLITE_DONE)
        return std::nullopt;
    if (code != SQLITE_ROW)
        return sqlite_failure(code, "queue.currentRead");
    return sqlite3_column_int64(row, 0);
}

Result<void> recover_local_current(Database& connection)
{
    const auto observed{dangling_current_revision(connection.get())};
    if (!observed)
        return std::unexpected{observed.error()};
    if (!*observed)
        return check_foreign_keys(connection.get());

    bool repaired{};
    auto result{transact(connection, TransactionMode::Write, [&](sqlite3* db) -> Result<void> {
        /* en: Only clear a current reference still dangling at the observed revision. Keep foreign keys on;
         * delete the dependent checkpoint first, then reject unrelated damage before committing either change.
         * zh_CN: 仅清除修订号未变且依然悬空的当前项引用。保持外键检查，先删除从属检查点；若有其他损坏，整笔不提交。 */
        const auto current{dangling_current_revision(db)};
        if (!current)
            return std::unexpected{current.error()};
        if (!*current)
            return check_foreign_keys(db);
        if (*current != *observed)
            return failure(ErrorCode::Conflict, "queue.conflict");
        if (**current == std::numeric_limits<std::int64_t>::max())
            return failure(ErrorCode::IntegrityFailure, "queue.revisionOverflow");
        if (auto cleared{edit_local_queue(db, "DELETE FROM queue_resume_checkpoint WHERE queue_id=?1")}; !cleared)
            return cleared;
        const auto now{
            std::chrono::floor<std::chrono::milliseconds>(std::chrono::system_clock::now()).time_since_epoch().count()};
        if (auto updated{
                edit_local_queue(db,
                                 "UPDATE queue_state SET current_item_id=NULL,revision=revision+1,updated_at=?3 "
                                 "WHERE queue_id=?1 AND revision=?2",
                                 **current, now)};
            !updated)
            return updated;
        if (sqlite3_changes(db) != 1)
            return failure(ErrorCode::Conflict, "queue.conflict");
        if (auto healthy{check_health(db)}; !healthy)
            return healthy;
        if (auto snapshot{read_local_queue(db)}; !snapshot)
            return std::unexpected{std::move(snapshot.error())};
        repaired = true;
        return {};
    })};
    if (result && repaired)
        std::clog << "queue.currentRepaired\n";
    return result;
}
} /* namespace database_detail */

} /* namespace tone_ferry::core::data */
