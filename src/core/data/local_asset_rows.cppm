module;

#include <coroutine>
#include <memory>
#include <ormpp/query.hpp>
#include <sqlite3.h>

module ToneFerry.Core.Data:LocalAssetRows;

import std;

namespace tone_ferry::core::data
{
/* en: Reflected names match the existing SQLite schema and generate the bound single-table projection.
 * zh_CN: 反射名称与已有 SQLite 表结构一致，用来生成绑定参数的单表投影。 */
struct local_assets
{
    std::string                 asset_id;
    std::string                 provider_id;
    std::string                 display_name;
    std::string                 path_hint;
    std::optional<std::string>  device_id;
    std::optional<std::string>  inode;
    std::optional<std::int64_t> file_size;
    std::optional<std::int64_t> modified_ns;
    std::optional<std::string>  content_fingerprint;
    std::string                 media_identity_json;
    std::string                 authorization_state;
    std::int64_t                created_at{};
    std::int64_t                updated_at{};
};

#pragma GCC diagnostic push
#pragma GCC diagnostic ignored "-Wunused-parameter"
YLT_REFL(local_assets, asset_id, provider_id, display_name, path_hint, device_id, inode, file_size, modified_ns,
         content_fingerprint, media_identity_json, authorization_state, created_at, updated_at);
#pragma GCC diagnostic pop

namespace
{
int decode_asset_column(sqlite3_stmt* row, int column, std::string& value)
{
    if (sqlite3_column_type(row, column) != SQLITE_TEXT)
        return SQLITE_MISMATCH;
    const auto* text{sqlite3_column_text(row, column)};
    if (!text)
        return SQLITE_NOMEM;
    value.assign(reinterpret_cast<const char*>(text), sqlite3_column_bytes(row, column));
    return SQLITE_OK;
}

int decode_asset_column(sqlite3_stmt* row, int column, std::int64_t& value)
{
    if (sqlite3_column_type(row, column) != SQLITE_INTEGER)
        return SQLITE_MISMATCH;
    value = sqlite3_column_int64(row, column);
    return SQLITE_OK;
}

template <typename T> int decode_asset_column(sqlite3_stmt* row, int column, std::optional<T>& value)
{
    return sqlite3_column_type(row, column) == SQLITE_NULL ? SQLITE_OK
                                                           : decode_asset_column(row, column, value.emplace());
}

struct AssetReader
{
    static constexpr auto db_type_v{ormpp::DBType::sqlite};
    sqlite3*              db_;

    template <std::same_as<local_assets> Row>
    std::expected<std::optional<Row>, int> query_s(const std::string& sql, const std::string& id) const
    {
        const auto    query{ormpp::generate_query_sql<Row>(db_type_v, sql)};
        sqlite3_stmt* raw{};
        const auto    prepared{sqlite3_prepare_v2(db_, query.c_str(), -1, &raw, nullptr)};
        const std::unique_ptr<sqlite3_stmt, decltype(&sqlite3_finalize)> statement{raw, sqlite3_finalize};
        if (prepared != SQLITE_OK)
            return std::unexpected{prepared};
        if (sqlite3_column_count(raw) != ylt::reflection::members_count_v<Row> ||
            sqlite3_bind_parameter_count(raw) != 1)
            return std::unexpected{SQLITE_MISMATCH};
        if (const auto bound{sqlite3_bind_text(raw, 1, id.c_str(), -1, SQLITE_TRANSIENT)}; bound != SQLITE_OK)
            return std::unexpected{bound};
        const auto step{sqlite3_step(raw)};
        if (step == SQLITE_DONE)
            return std::nullopt;
        if (step != SQLITE_ROW)
            return std::unexpected{step};
        Row asset;
        int decoded{SQLITE_OK};
        ylt::reflection::for_each(asset, [&](auto& field, auto, auto index) {
            if (decoded == SQLITE_OK)
                decoded = decode_asset_column(raw, static_cast<int>(index), field);
        });
        if (decoded != SQLITE_OK)
            return std::unexpected{decoded};
        const auto end{sqlite3_step(raw)};
        if (end != SQLITE_DONE)
            return std::unexpected{end == SQLITE_ROW ? SQLITE_MISMATCH : end};
        return asset;
    }
};
} /* namespace */

std::expected<std::optional<local_assets>, int> read_local_asset_row(sqlite3* db, const std::string& id)
{
    AssetReader reader{db};
    auto        result{ormpp::select_all(&reader)
                           .from<local_assets>()
                           .where(ormpp::col_info<std::string>{"asset_id", "local_assets", {}}.param())
                           .collect(id)};
    return result;
}
} /* namespace tone_ferry::core::data */
