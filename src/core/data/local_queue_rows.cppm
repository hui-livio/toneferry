module;

#include <coroutine>
#include <ormpp/dbng.hpp>
#include <sqlite3.h>

module ToneFerry.Core.Data:LocalQueueRows;

import std;

namespace tone_ferry::core::data
{
inline constexpr char kLocalQueueId[]{"local"};

using LocalQueueRow = std::tuple<std::int64_t, std::optional<std::string>, std::optional<std::string>,
                                 std::optional<std::string>, std::optional<std::int64_t>, bool>;

namespace
{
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
            auto& [revision, current, item, track, position, protectedState]{rows.emplace_back()};
            if (sqlite3_column_type(raw, 0) != SQLITE_INTEGER || sqlite3_column_type(raw, 5) != SQLITE_INTEGER)
                return std::unexpected{SQLITE_MISMATCH};
            revision       = sqlite3_column_int64(raw, 0);
            protectedState = sqlite3_column_int(raw, 5) != 0;
            for (int column{1}; column <= 3; ++column)
            {
                const auto type{sqlite3_column_type(raw, column)};
                if (type == SQLITE_NULL)
                    continue;
                if (type != SQLITE_TEXT)
                    return std::unexpected{SQLITE_MISMATCH};
                const auto* text{sqlite3_column_text(raw, column)};
                if (!text)
                    return std::unexpected{SQLITE_NOMEM};
                auto& field{column == 1 ? current : column == 2 ? item : track};
                field.emplace(reinterpret_cast<const char*>(text), sqlite3_column_bytes(raw, column));
            }
            if (const auto type{sqlite3_column_type(raw, 4)}; type == SQLITE_INTEGER)
                position = sqlite3_column_int64(raw, 4);
            else if (type != SQLITE_NULL)
                return std::unexpected{SQLITE_MISMATCH};
        }
        return rows;
    }
};
} /* namespace */

/* en: State and ordered entries share one snapshot; a LEFT JOIN retains the revision of an empty queue.
 * zh_CN: 状态与排序后的队列项共享同一快照；LEFT JOIN 保留空队列的修订号。 */
std::expected<std::vector<LocalQueueRow>, int> read_local_queue_rows(sqlite3* db)
{
    ormpp::dbng<BoundQueueQuery> reader{db};
    return reader.query_s<LocalQueueRow>(
        "SELECT q.revision,q.current_item_id,i.item_id,i.track_id,i.position,"
        "q.shuffle!=0 OR EXISTS(SELECT 1 FROM queue_resume_checkpoint c WHERE c.queue_id=q.queue_id) "
        "FROM queue_state q LEFT JOIN queue_items i ON i.queue_id=q.queue_id WHERE q.queue_id=?1 ORDER BY i.position",
        kLocalQueueId);
}
} /* namespace tone_ferry::core::data */
