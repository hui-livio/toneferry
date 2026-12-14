module;

#include <coroutine>
#include <ormpp/dbng.hpp>
#include <sqlite3.h>

module ToneFerry.Core.Data:LocalLibraryRows;

import std;

namespace tone_ferry::core::data
{

using LibraryRow = std::tuple<std::string, std::string>;

namespace
{
struct LibraryQuery
{
    sqlite3* db_;

    void disconnect()
    {
    }

    template <std::same_as<LibraryRow> Row>
    std::expected<std::vector<Row>, int> query_s(const std::string& sql, const auto&... values)
    {
        sqlite3_stmt* raw{};
        const auto    code{sqlite3_prepare_v2(db_, sql.c_str(), -1, &raw, nullptr)};
        const std::unique_ptr<sqlite3_stmt, decltype(&sqlite3_finalize)> statement{raw, sqlite3_finalize};
        if (code != SQLITE_OK)
            return std::unexpected{code};
        if (sqlite3_column_count(raw) != 2 || !std::cmp_equal(sqlite3_bind_parameter_count(raw), sizeof...(values)))
            return std::unexpected{SQLITE_MISMATCH};
        [[maybe_unused]] int parameter{};
        for (const int bound : std::array<int, sizeof...(values)>{
                 sqlite3_bind_text64(raw, ++parameter, values.data(), values.size(), SQLITE_TRANSIENT, SQLITE_UTF8)...})
            if (bound != SQLITE_OK)
                return std::unexpected{bound};
        std::vector<Row> rows;
        for (auto step{sqlite3_step(raw)}; step != SQLITE_DONE; step = sqlite3_step(raw))
        {
            if (step != SQLITE_ROW)
                return std::unexpected{step};
            auto& [id, title]{rows.emplace_back()};
            int column{};
            for (auto* field : {&id, &title})
            {
                if (sqlite3_column_type(raw, column) != SQLITE_TEXT)
                    return std::unexpected{SQLITE_MISMATCH};
                const auto* value{sqlite3_column_text(raw, column)};
                if (!value)
                    return std::unexpected{SQLITE_NOMEM};
                field->assign(reinterpret_cast<const char*>(value),
                              static_cast<std::size_t>(sqlite3_column_bytes(raw, column)));
                ++column;
            }
        }
        return rows;
    }
};
} /* namespace */

std::expected<std::vector<LibraryRow>, int> read_local_library_rows(sqlite3* db, bool favorites)
{
    ormpp::dbng<LibraryQuery> reader{db};
    return reader.query_s<LibraryRow>(
        favorites ? "SELECT t.track_id,t.title FROM favorites f JOIN tracks t USING(track_id) "
                    "ORDER BY f.created_at DESC,f.rowid DESC"
                  : "SELECT t.track_id,t.title FROM play_history h JOIN tracks t USING(track_id) "
                    "ORDER BY h.started_at DESC,h.rowid DESC LIMIT 50");
}

std::expected<std::vector<LibraryRow>, int> read_favorite_route(sqlite3* db, const std::string& track,
                                                                const std::string& owner)
{
    ormpp::dbng<LibraryQuery> reader{db};
    return reader.query_s<LibraryRow>(
        "SELECT s.source_id,s.stable_id FROM favorites f JOIN track_sources s USING(track_id) "
        "WHERE f.track_id=?1 AND s.provider_id=?2 AND s.account_id IS NULL ORDER BY s.rowid DESC LIMIT 1",
        track, owner);
}
} /* namespace tone_ferry::core::data */
