module;

#include <coroutine>
#include <ormpp/dbng.hpp>
#include <sqlite3.h>

module ToneFerry.Core.Data:LocalLibraryRows;

import std;
import :Api;

namespace tone_ferry::core::data
{

using LibraryRow      = std::tuple<std::string, std::string>;
using LocalSearchRow  = std::tuple<std::string, std::string, std::string, std::string>;
using LyricsOffsetRow = std::tuple<std::int64_t>;

namespace
{
int decode_field(sqlite3_stmt* row, int column, std::string& field)
{
    if (sqlite3_column_type(row, column) != SQLITE_TEXT)
        return SQLITE_MISMATCH;
    const auto* value{sqlite3_column_text(row, column)};
    if (!value)
        return SQLITE_NOMEM;
    field.assign(reinterpret_cast<const char*>(value), static_cast<std::size_t>(sqlite3_column_bytes(row, column)));
    return SQLITE_OK;
}

int decode_field(sqlite3_stmt* row, int column, std::int64_t& field)
{
    if (sqlite3_column_type(row, column) != SQLITE_INTEGER)
        return SQLITE_MISMATCH;
    field = sqlite3_column_int64(row, column);
    return SQLITE_OK;
}

struct LibraryQuery
{
    sqlite3* db_;

    void disconnect()
    {
    }

    template <typename Row>
        requires std::same_as<Row, LibraryRow> || std::same_as<Row, LyricsOffsetRow> ||
                 std::same_as<Row, LocalSearchRow>
    std::expected<std::vector<Row>, int> query_s(const std::string& sql, const auto&... values)
    {
        sqlite3_stmt* raw{};
        const auto    code{sqlite3_prepare_v2(db_, sql.c_str(), -1, &raw, nullptr)};
        const std::unique_ptr<sqlite3_stmt, decltype(&sqlite3_finalize)> statement{raw, sqlite3_finalize};
        if (code != SQLITE_OK)
            return std::unexpected{code};
        if (!std::cmp_equal(sqlite3_column_count(raw), std::tuple_size_v<Row>) ||
            !std::cmp_equal(sqlite3_bind_parameter_count(raw), sizeof...(values)))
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
            int        column{};
            const auto decoded{
                std::apply([&](auto&... fields) { return std::array{decode_field(raw, column++, fields)...}; },
                           rows.emplace_back())};
            if (const auto error{std::ranges::find_if(decoded, [](int result) { return result != SQLITE_OK; })};
                error != decoded.end())
                return std::unexpected{*error};
        }
        return rows;
    }
};
} /* namespace */

std::expected<std::vector<LibraryRow>, int> read_favorites(sqlite3* db)
{
    ormpp::dbng<LibraryQuery> reader{db};
    return reader.query_s<LibraryRow>("SELECT t.track_id,t.title FROM favorites f JOIN tracks t USING(track_id) "
                                      "ORDER BY f.created_at DESC,f.rowid DESC");
}

std::expected<std::vector<LibraryRow>, int> read_recent_plays(sqlite3* db, RecentPlayView view)
{
    ormpp::dbng<LibraryQuery> reader{db};
    if (view == RecentPlayView::Events)
        return reader.query_s<LibraryRow>("SELECT t.track_id,t.title FROM play_history h JOIN tracks t USING(track_id) "
                                          "ORDER BY h.started_at DESC,h.rowid DESC LIMIT 50");

    /* en: Eliminate older events before limiting the page. Separate index lookups for later timestamps
       and equal-time ties match the retention order without scanning every play of a repeated track.
       zh_CN: 先排除旧事件再限制条数。按更晚时间和同一时间下更大行号分别查索引，
       与历史保留顺序一致，避免为每条候选遍历同一曲目的所有播放。 */
    return reader.query_s<LibraryRow>(R"sql(
        SELECT t.track_id,t.title FROM play_history h JOIN tracks t USING(track_id)
        WHERE NOT EXISTS (SELECT 1 FROM play_history p
                          WHERE p.track_id=h.track_id AND p.started_at>h.started_at)
          AND NOT EXISTS (SELECT 1 FROM play_history p
                          WHERE p.track_id=h.track_id AND p.started_at=h.started_at AND p.rowid>h.rowid)
        ORDER BY h.started_at DESC,h.rowid DESC LIMIT 50
    )sql");
}

std::expected<std::vector<LocalSearchRow>, int> read_local_search_rows(sqlite3* db, const std::string& owner,
                                                                       const std::string& after, std::string_view query,
                                                                       std::uint32_t fetch)
{
    /* en: Page by authorized source before expanding artists. A match on one artist must return all credits.
     * zh_CN: 先按授权来源分页再展开艺术家。命中一位艺术家时也应返回完整署名。 */
    ormpp::dbng<LibraryQuery> reader{db};
    return reader.query_s<LocalSearchRow>(R"sql(
        WITH candidates AS (
            SELECT s.stable_id, t.track_id, t.album_title,
                   COALESCE(NULLIF(t.title,''), a.display_name) AS label
            FROM track_sources s
            JOIN tracks t ON t.track_id=s.track_id
            JOIN local_assets a ON a.asset_id=s.stable_id AND a.provider_id=s.provider_id
            WHERE s.provider_id=?1 AND s.account_id IS NULL AND s.stable_id>?2
              AND a.authorization_state='active'
        ), page AS (
            SELECT stable_id, track_id, label, album_title FROM candidates c
            WHERE instr(label,?3)>0 OR instr(album_title,?3)>0
               OR EXISTS (SELECT 1 FROM track_artists m
                          WHERE m.track_id=c.track_id AND instr(m.display_name,?3)>0)
            ORDER BY stable_id LIMIT ?4
        )
        SELECT p.stable_id,p.label,COALESCE(p.album_title,''),COALESCE(a.display_name,'')
        FROM page p LEFT JOIN track_artists a ON a.track_id=p.track_id
        ORDER BY p.stable_id,a.artist_index
    )sql",
                                          owner, after, query, std::to_string(fetch));
}

std::expected<std::vector<LibraryRow>, int> read_local_source_route(sqlite3* db, const std::string& stable,
                                                                    const std::string& owner)
{
    ormpp::dbng<LibraryQuery> reader{db};
    return reader.query_s<LibraryRow>(
        "SELECT track_id,source_id FROM track_sources WHERE stable_id=?1 AND provider_id=?2 AND account_id IS NULL",
        stable, owner);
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

std::expected<std::vector<LyricsOffsetRow>, int> read_lyrics_offset_rows(sqlite3* db, const std::string& track)
{
    ormpp::dbng<LibraryQuery> reader{db};
    return reader.query_s<LyricsOffsetRow>(
        "SELECT COALESCE(o.offset_ms,0) FROM tracks t LEFT JOIN lyrics_offsets o USING(track_id) WHERE t.track_id=?1",
        track);
}
} /* namespace tone_ferry::core::data */
