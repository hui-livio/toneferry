module;

#include <coroutine>
#include <memory>
#include <ormpp/query.hpp>
#include <sqlite3.h>

module ToneFerry.Core.Data:SettingsRows;

import std;

namespace tone_ferry::core::data
{
/* en: Member names are persisted column names. ormpp generates the explicit projection from this reflection list.
   zh_CN: 成员名即持久化列名；ormpp 通过这份反射列表生成显式投影。 */
struct Settings
{
    std::string  key;
    std::string  value_json;
    std::int64_t revision{};
    std::int64_t updated_at{};
};

#pragma GCC diagnostic push
#pragma GCC diagnostic ignored "-Wunused-parameter"
YLT_REFL(Settings, key, value_json, revision, updated_at);
#pragma GCC diagnostic pop

namespace
{
int decode(sqlite3_stmt* statement, int column, std::int64_t& value)
{
    if (sqlite3_column_type(statement, column) != SQLITE_INTEGER)
    {
        return SQLITE_MISMATCH;
    }
    value = sqlite3_column_int64(statement, column);
    return SQLITE_OK;
}

int decode(sqlite3_stmt* statement, int column, std::string& value)
{
    if (sqlite3_column_type(statement, column) != SQLITE_TEXT)
    {
        return SQLITE_MISMATCH;
    }
    const auto* text{sqlite3_column_text(statement, column)};
    if (!text)
    {
        return SQLITE_NOMEM;
    }
    value.assign(reinterpret_cast<const char*>(text),
                 static_cast<std::size_t>(sqlite3_column_bytes(statement, column)));
    return SQLITE_OK;
}

struct SettingsReader
{
    static constexpr auto db_type_v{ormpp::DBType::sqlite};
    sqlite3*              db_;

    /* en: Backend hook for the argument-free entity scan. Never publish a partial result or coerce SQLite types.
       zh_CN: 无参数实体扫描的后端钩子。不得返回部分结果，也不对 SQLite 存储类型做隐式转换。 */
    template <std::same_as<Settings> Row>
    std::expected<std::vector<Row>, int> query_s(const std::string& condition) const
    {
        const auto    sql{ormpp::generate_query_sql<Row>(db_type_v, condition)};
        sqlite3_stmt* raw{};
        const auto    code{sqlite3_prepare_v2(db_, sql.c_str(), -1, &raw, nullptr)};
        const std::unique_ptr<sqlite3_stmt, decltype(&sqlite3_finalize)> statement{raw, sqlite3_finalize};
        if (code != SQLITE_OK)
        {
            return std::unexpected{code};
        }
        if (sqlite3_column_count(raw) != ylt::reflection::members_count_v<Row> ||
            sqlite3_bind_parameter_count(raw) != 0)
        {
            return std::unexpected{SQLITE_MISMATCH};
        }
        std::vector<Row> rows;
        for (auto step{sqlite3_step(raw)}; step != SQLITE_DONE; step = sqlite3_step(raw))
        {
            if (step != SQLITE_ROW)
            {
                return std::unexpected{step};
            }
            auto& row{rows.emplace_back()};
            int   decoded{SQLITE_OK};
            ylt::reflection::for_each(row, [&](auto& field, auto, auto index) {
                if (decoded == SQLITE_OK)
                {
                    decoded = decode(raw, static_cast<int>(index), field);
                }
            });
            if (decoded != SQLITE_OK)
            {
                return std::unexpected{decoded};
            }
        }
        return rows;
    }
};
} /* namespace */

/* en: A single statement on the borrowed connection gives the value and every revision the same SQLite snapshot.
   zh_CN: 在借用连接上以一条语句读取设置值和全部修订号，确保它们来自同一个 SQLite 快照。 */
std::expected<std::vector<Settings>, int> read_settings(sqlite3* db)
{
    SettingsReader reader{db};
    return ormpp::select_all(&reader).from<Settings>().collect();
}
} /* namespace tone_ferry::core::data */
