module;

#include <coroutine>
#include <ormpp/dbng.hpp>
#include <sqlite3.h>

module ToneFerry.Core.Data:LocalQueueRows;

import std;
import ToneFerry.Core.Domain;

namespace tone_ferry::core::data
{
inline constexpr char kLocalQueueId[]{"local"};

struct CheckpointRow
{
    std::optional<std::string>   source_;
    std::optional<std::string>   variant_;
    std::optional<std::string>   version_;
    std::uint32_t                positionMs_{};
    std::optional<std::uint32_t> previewEndMs_;
};

struct SelectionRow
{
    std::optional<std::string> source_;
    std::optional<std::string> provider_;
    std::optional<std::string> stableId_;
};

using LocalQueueRow =
    std::tuple<std::int64_t, std::optional<std::string>, std::optional<std::string>, std::optional<std::string>,
               std::optional<std::int64_t>, bool, std::optional<CheckpointRow>, std::optional<SelectionRow>, bool,
               std::optional<std::string>, domain::PlaybackOptions, std::optional<std::int64_t>>;

namespace
{
std::expected<std::optional<std::string>, int> queue_text(sqlite3_stmt* row, int column)
{
    const auto type{sqlite3_column_type(row, column)};
    if (type == SQLITE_NULL)
        return std::nullopt;
    if (type != SQLITE_TEXT)
        return std::unexpected{SQLITE_MISMATCH};
    const auto* text{sqlite3_column_text(row, column)};
    if (!text)
        return std::unexpected{SQLITE_NOMEM};
    return std::string{reinterpret_cast<const char*>(text),
                       static_cast<std::size_t>(sqlite3_column_bytes(row, column))};
}

struct BoundQueueQuery
{
    sqlite3* db_;

    void disconnect()
    {
    }

    template <std::same_as<LocalQueueRow> Row>
    std::expected<std::vector<Row>, int> query_s(const std::string& sql, const char* queue)
    {
        sqlite3_stmt* raw{};
        const auto    prepared{sqlite3_prepare_v2(db_, sql.c_str(), -1, &raw, nullptr)};
        const std::unique_ptr<sqlite3_stmt, decltype(&sqlite3_finalize)> statement{raw, sqlite3_finalize};
        if (prepared != SQLITE_OK)
            return std::unexpected{prepared};
        if (const auto bound{sqlite3_bind_text(raw, 1, queue, -1, SQLITE_STATIC)}; bound != SQLITE_OK)
            return std::unexpected{bound};
        std::vector<Row> rows;
        for (auto code{sqlite3_step(raw)}; code != SQLITE_DONE; code = sqlite3_step(raw))
        {
            if (code != SQLITE_ROW)
                return std::unexpected{code};
            auto& [revision, current, item, track, position, protectedState, checkpoint, selection, unavailable, title,
                   options, rank]{rows.emplace_back()};
            if (sqlite3_column_type(raw, 0) != SQLITE_INTEGER || sqlite3_column_type(raw, 5) != SQLITE_INTEGER ||
                (sqlite3_column_type(raw, 14) != SQLITE_INTEGER && sqlite3_column_type(raw, 14) != SQLITE_NULL))
                return std::unexpected{SQLITE_MISMATCH};
            const auto mode{queue_text(raw, 16)};
            if (!mode || !*mode)
                return std::unexpected{SQLITE_MISMATCH};
            if (**mode == "off")
                options.repeat_ = domain::RepeatMode::Off;
            else if (**mode == "all")
                options.repeat_ = domain::RepeatMode::All;
            else if (**mode == "one")
                options.repeat_ = domain::RepeatMode::One;
            else
                return std::unexpected{SQLITE_MISMATCH};
            const auto volume{sqlite3_column_double(raw, 18)};
            const auto last{sqlite3_column_double(raw, 20)};
            const auto flag = [raw](int column) {
                return sqlite3_column_type(raw, column) == SQLITE_INTEGER &&
                       (sqlite3_column_int64(raw, column) == 0 || sqlite3_column_int64(raw, column) == 1);
            };
            if (!flag(17) || !flag(19) || sqlite3_column_type(raw, 18) != SQLITE_FLOAT ||
                sqlite3_column_type(raw, 20) != SQLITE_FLOAT ||
                !(volume >= 0 && volume <= 1 && last > 0 && last <= 1) || static_cast<float>(last) == 0)
                return std::unexpected{SQLITE_MISMATCH};
            options.shuffle_           = sqlite3_column_int(raw, 17) != 0;
            options.muted_             = sqlite3_column_int(raw, 19) != 0;
            options.volume_            = static_cast<float>(volume);
            options.lastNonzeroVolume_ = static_cast<float>(last);
            if (sqlite3_column_type(raw, 21) == SQLITE_INTEGER)
                rank = sqlite3_column_int64(raw, 21);
            else if (sqlite3_column_type(raw, 21) != SQLITE_NULL)
                return std::unexpected{SQLITE_MISMATCH};
            revision       = sqlite3_column_int64(raw, 0);
            protectedState = sqlite3_column_int(raw, 5) != 0;
            unavailable    = sqlite3_column_int(raw, 14) != 0;
            auto label{queue_text(raw, 15)};
            if (!label)
                return std::unexpected{label.error()};
            title = std::move(*label);
            int column{1};
            for (auto* field : {&current, &item, &track})
            {
                auto text{queue_text(raw, column++)};
                if (!text)
                    return std::unexpected{text.error()};
                *field = std::move(*text);
            }
            if (const auto type{sqlite3_column_type(raw, 4)}; type == SQLITE_INTEGER)
                position = sqlite3_column_int64(raw, 4);
            else if (type != SQLITE_NULL)
                return std::unexpected{SQLITE_MISMATCH};
            if (sqlite3_column_type(raw, 6) != SQLITE_NULL)
            {
                auto& saved{checkpoint.emplace()};
                column = 6;
                for (auto* field : {&saved.source_, &saved.variant_, &saved.version_})
                {
                    auto text{queue_text(raw, column++)};
                    if (!text)
                        return std::unexpected{text.error()};
                    *field = std::move(*text);
                }
                saved.positionMs_ = static_cast<std::uint32_t>(sqlite3_column_int64(raw, 9));
                if (sqlite3_column_type(raw, 10) != SQLITE_NULL)
                    saved.previewEndMs_ = static_cast<std::uint32_t>(sqlite3_column_int64(raw, 10));
            }
            if (sqlite3_column_type(raw, 11) != SQLITE_NULL)
            {
                auto& selected{selection.emplace()};
                column = 11;
                for (auto* field : {&selected.source_, &selected.provider_, &selected.stableId_})
                {
                    auto text{queue_text(raw, column++)};
                    if (!text)
                        return std::unexpected{text.error()};
                    *field = std::move(*text);
                }
            }
        }
        return rows;
    }
};
} /* namespace */

/* en: LEFT JOIN preserves an empty queue and omits malformed or unrelated checkpoints without hiding their
 * existence from the write guard. The join also bounds the millisecond fields before narrowing them.
 * zh_CN: LEFT JOIN 保留空队列，仅在投影中忽略无效或归属不符的检查点，写入保护仍能看到其存在。
 * 联接条件还在毫秒值窄化前检查其范围。 */
std::expected<std::vector<LocalQueueRow>, int> read_local_queue_rows(sqlite3* db)
{
    ormpp::dbng<BoundQueueQuery> reader{db};
    return reader.query_s<LocalQueueRow>(
        "SELECT q.revision,q.current_item_id,i.item_id,i.track_id,i.position,"
        "q.shuffle!=0 OR EXISTS(SELECT 1 FROM queue_resume_checkpoint p WHERE p.queue_id=q.queue_id),"
        "c.source_id,c.variant_id,c.media_version_id,c.position_ms,c.preview_end_ms,"
        "selected.source_id,selected.provider_id,selected.stable_id,"
        "i.unavailable OR NOT EXISTS(SELECT 1 FROM local_assets a WHERE a.asset_id=selected.stable_id "
        "AND a.provider_id=selected.provider_id AND "
        "a.authorization_state='active'),t.title,q.repeat_mode,q.shuffle,q.volume,q.muted,q.last_nonzero_volume,i."
        "shuffle_rank "
        "FROM queue_state q LEFT JOIN queue_items i ON i.queue_id=q.queue_id "
        "LEFT JOIN tracks t ON t.track_id=i.track_id "
        "LEFT JOIN queue_resume_checkpoint c ON c.queue_id=q.queue_id AND c.item_id=q.current_item_id "
        "AND c.item_id=i.item_id AND c.track_id=i.track_id "
        "AND EXISTS(SELECT 1 FROM track_sources s WHERE s.source_id=c.source_id AND s.track_id=c.track_id) "
        "AND typeof(c.source_id)='text' AND typeof(c.media_version_id)='text' "
        "AND (c.variant_id IS NULL OR typeof(c.variant_id)='text') "
        "AND typeof(c.position_ms)='integer' AND c.position_ms BETWEEN 1 AND 4294967295 "
        "AND ((c.extent='full' AND c.preview_end_ms IS NULL) OR "
        "(c.extent='preview' AND typeof(c.preview_end_ms)='integer' "
        "AND c.preview_end_ms BETWEEN c.position_ms AND 4294967295)) "
        "LEFT JOIN track_sources selected ON selected.source_id=i.selected_source_id "
        "AND selected.track_id=i.track_id AND selected.account_id IS NULL "
        "AND typeof(selected.source_id)='text' AND typeof(selected.provider_id)='text' "
        "AND typeof(selected.stable_id)='text' WHERE q.queue_id=?1 ORDER BY i.position",
        kLocalQueueId);
}
} /* namespace tone_ferry::core::data */
