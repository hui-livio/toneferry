module;

#include <coroutine>
#include <memory>
#include <ormpp/dbng.hpp>
#include <ormpp/query.hpp>
#include <sqlite3.h>

module ToneFerry.Core.Data:PluginStorageRows;

import std;

namespace tone_ferry::core::data
{
inline constexpr std::size_t kPluginValueLimit{256 * 1024};
using StorageBytes = std::vector<std::byte>;
using StorageValue = std::optional<StorageBytes>;
/* en: NULL key is the LEFT JOIN sentinel for an authorized but empty namespace. Only the requested value is copied.
   zh_CN: NULL 键是 LEFT JOIN 对已授权空空间的标记。仅复制指定键的值。 */
using StorageProjection = std::tuple<std::optional<std::string>, std::int64_t, StorageValue>;

/* en: Reflect only the two columns needed before the worker starts. Slot metadata stays on Database.
 * zh_CN: 仅映射启动 Worker 前所需的两列，版本槽元数据留在 Database 域。 */
struct plugins
{
    std::string                   state;
    std::array<unsigned char, 32> pinned_signer_public_key;
};

namespace
{
struct ActivationReader
{
    static constexpr auto db_type_v{ormpp::DBType::sqlite};
    sqlite3*              db_;

    template <std::same_as<plugins> Row>
    std::expected<std::optional<Row>, int> query_s(const std::string& condition, const std::string& id) const
    {
        const auto    sql{ormpp::generate_query_sql<Row>(db_type_v, condition)};
        sqlite3_stmt* raw{};
        const auto    prepared{sqlite3_prepare_v2(db_, sql.c_str(), -1, &raw, nullptr)};
        const std::unique_ptr<sqlite3_stmt, decltype(&sqlite3_finalize)> statement{raw, sqlite3_finalize};
        if (prepared != SQLITE_OK)
            return std::unexpected{prepared};
        const auto bound{sqlite3_bind_text64(raw, 1, id.data(), id.size(), SQLITE_TRANSIENT, SQLITE_UTF8)};
        if (bound != SQLITE_OK)
            return std::unexpected{bound};
        const auto step{sqlite3_step(raw)};
        if (step == SQLITE_DONE)
            return std::nullopt;
        if (step != SQLITE_ROW)
            return std::unexpected{step};
        Row row;
        if (sqlite3_column_count(raw) != 2 || sqlite3_column_type(raw, 0) != SQLITE_TEXT ||
            sqlite3_column_type(raw, 1) != SQLITE_BLOB ||
            std::cmp_not_equal(sqlite3_column_bytes(raw, 1), row.pinned_signer_public_key.size()))
            return std::unexpected{SQLITE_MISMATCH};
        const auto* state{sqlite3_column_text(raw, 0)};
        const auto* key{static_cast<const unsigned char*>(sqlite3_column_blob(raw, 1))};
        if (!state || !key)
            return std::unexpected{SQLITE_NOMEM};
        row.state.assign(reinterpret_cast<const char*>(state), sqlite3_column_bytes(raw, 0));
        std::ranges::copy_n(key, row.pinned_signer_public_key.size(), row.pinned_signer_public_key.begin());
        const auto end{sqlite3_step(raw)};
        if (end != SQLITE_DONE)
            return std::unexpected{end == SQLITE_ROW ? SQLITE_MISMATCH : end};
        return row;
    }
};

struct BoundStorageQuery
{
    sqlite3* db_;

    /* en: dbng owns the adapter, not the borrowed Database-domain connection.
       zh_CN: dbng 拥有适配器，不拥有从 Database 执行域借用的连接。 */
    void disconnect()
    {
    }

    template <std::same_as<StorageProjection> Row>
    std::expected<std::vector<Row>, int> query_s(const std::string& sql, std::string_view plugin,
                                                 std::string_view version, std::optional<std::string_view> key,
                                                 std::int64_t limit)
    {
        sqlite3_stmt* raw{};
        const auto    prepared{sqlite3_prepare_v2(db_, sql.c_str(), -1, &raw, nullptr)};
        const std::unique_ptr<sqlite3_stmt, decltype(&sqlite3_finalize)> statement{raw, sqlite3_finalize};
        if (prepared != SQLITE_OK)
            return std::unexpected{prepared};
        if (sqlite3_bind_parameter_count(raw) != 4 || sqlite3_column_count(raw) != 3)
            return std::unexpected{SQLITE_MISMATCH};
        const auto text = [&](int index, std::string_view value) {
            return sqlite3_bind_text64(raw, index, value.empty() ? "" : value.data(), value.size(), SQLITE_TRANSIENT,
                                       SQLITE_UTF8);
        };
        for (auto code : {text(1, plugin), text(2, version), key ? text(3, *key) : sqlite3_bind_null(raw, 3),
                          sqlite3_bind_int64(raw, 4, limit)})
            if (code != SQLITE_OK)
                return std::unexpected{code};
        std::vector<Row> rows;
        for (auto code{sqlite3_step(raw)}; code != SQLITE_DONE; code = sqlite3_step(raw))
        {
            if (code != SQLITE_ROW)
                return std::unexpected{code};
            auto& [name, size, value]{rows.emplace_back()};
            if (sqlite3_column_type(raw, 0) == SQLITE_NULL && sqlite3_column_type(raw, 1) == SQLITE_NULL &&
                sqlite3_column_type(raw, 2) == SQLITE_NULL)
                continue;
            if (sqlite3_column_type(raw, 0) != SQLITE_TEXT || sqlite3_column_type(raw, 1) != SQLITE_INTEGER)
                return std::unexpected{SQLITE_MISMATCH};
            size = sqlite3_column_int64(raw, 1);
            if (size < 0 || std::cmp_greater(size, kPluginValueLimit))
                return std::unexpected{SQLITE_MISMATCH};
            const auto* keyText{sqlite3_column_text(raw, 0)};
            if (!keyText)
                return std::unexpected{SQLITE_NOMEM};
            name.emplace(reinterpret_cast<const char*>(keyText),
                         static_cast<std::size_t>(sqlite3_column_bytes(raw, 0)));
            if (key && *key == *name)
            {
                if (sqlite3_column_type(raw, 2) != SQLITE_BLOB || sqlite3_column_bytes(raw, 2) != size)
                    return std::unexpected{SQLITE_MISMATCH};
                value.emplace();
                if (size != 0)
                {
                    const auto* bytes{static_cast<const std::byte*>(sqlite3_column_blob(raw, 2))};
                    if (!bytes)
                        return std::unexpected{SQLITE_NOMEM};
                    value->assign(bytes, bytes + size);
                }
            }
        }
        return rows;
    }
};
} /* namespace */

using SlotRow = std::array<std::string, 5>;

namespace
{
struct SlotReader
{
    sqlite3* db_;

    void disconnect()
    {
    }

    template <std::same_as<SlotRow> Row>
    std::expected<std::vector<Row>, int> query_s(const std::string& sql, const std::string& id) const
    {
        sqlite3_stmt* raw{};
        const auto    prepared{sqlite3_prepare_v2(db_, sql.c_str(), -1, &raw, nullptr)};
        const std::unique_ptr<sqlite3_stmt, decltype(&sqlite3_finalize)> statement{raw, sqlite3_finalize};
        if (prepared != SQLITE_OK)
            return std::unexpected{prepared};
        const auto bound{sqlite3_bind_text64(raw, 1, id.data(), id.size(), SQLITE_TRANSIENT, SQLITE_UTF8)};
        if (bound != SQLITE_OK)
            return std::unexpected{bound};
        std::vector<Row> rows;
        for (;;)
        {
            const auto step{sqlite3_step(raw)};
            if (step == SQLITE_DONE)
                return rows;
            if (step != SQLITE_ROW)
                return std::unexpected{step};
            auto& row{rows.emplace_back()};
            for (int i{}; i < 5; ++i)
            {
                if (sqlite3_column_type(raw, i) != SQLITE_TEXT)
                    return std::unexpected{SQLITE_MISMATCH};
                const auto* value{sqlite3_column_text(raw, i)};
                if (!value)
                    return std::unexpected{SQLITE_NOMEM};
                row[i].assign(reinterpret_cast<const char*>(value), sqlite3_column_bytes(raw, i));
            }
        }
    }
};
} /* namespace */

/* en: Keep broken references visible. Only a genuinely empty slot may disappear from the result.
 * zh_CN: 保留损坏的引用以供拒绝，仅真正的空槽可从结果中消失。 */
std::expected<std::vector<SlotRow>, int> read_plugin_slots(sqlite3* db, const std::string& id)
{
    ormpp::dbng<SlotReader> reader{db};
    return reader.query_s<SlotRow>(
        "SELECT CASE WHEN v.trust_state='Trusted' AND v.package_path='versions/'||v.version||'/provider.zip' "
        "AND ((s.n=0 AND p.package_digest=v.package_digest AND p.signer_key_id=v.signer_key_id "
        "AND p.manifest_json=v.manifest_json) OR (s.n=1 AND p.active_version<>p.previous_version)) "
        "THEN v.version END,v.package_digest,v.signer_key_id,v.signer_public_key_fingerprint,v.manifest_json "
        "FROM plugins p CROSS JOIN (SELECT 0 AS n UNION ALL SELECT 1) s "
        "LEFT JOIN plugin_versions v ON v.plugin_id=p.plugin_id AND "
        "v.version=CASE s.n WHEN 0 THEN p.active_version ELSE p.previous_version END "
        "WHERE p.plugin_id=?1 AND (CASE s.n WHEN 0 THEN p.active_version ELSE p.previous_version END) IS NOT NULL "
        "ORDER BY s.n",
        id);
}

std::expected<std::optional<plugins>, int> read_plugin_activation(sqlite3* db, const std::string& id)
{
    ActivationReader reader{db};
    return ormpp::select_all(&reader)
        .from<plugins>()
        .where(ormpp::col_info<std::string>{"plugin_id", "plugins", {}}.param())
        .collect(id);
}

/* en: This projection joins the installed slot, its trust record and only its storage. A malformed size becomes
   NULL, never zero. Fetch one extra key to detect quota overflow without collecting an unbounded result.
   zh_CN: 投影联接已安装活动槽、其信任记录和本槽存储。坏大小映射为 NULL 而非零；多取一键可发现超额而不收集无界结果。 */
std::expected<std::vector<StorageProjection>, int> read_plugin_storage_rows(sqlite3* db, std::string_view plugin,
                                                                            std::string_view                version,
                                                                            std::optional<std::string_view> key,
                                                                            std::uint32_t                   maxKeys)
{
    ormpp::dbng<BoundStorageQuery> reader{db};
    return reader.query_s<StorageProjection>(
        "SELECT s.key, CASE WHEN typeof(s.value_blob)='blob' AND typeof(s.value_size)='integer' "
        "AND s.value_size=length(s.value_blob) AND typeof(s.updated_at)='integer' THEN s.value_size END, "
        "CASE WHEN s.key=?3 THEN s.value_blob END "
        "FROM plugins p JOIN plugin_versions v ON v.plugin_id=p.plugin_id AND v.version=p.active_version "
        "LEFT JOIN plugin_storage s ON s.plugin_id=v.plugin_id AND s.storage_version=v.version "
        "WHERE p.plugin_id=?1 AND p.active_version=?2 AND p.state='enabled' AND v.trust_state='Trusted' "
        "ORDER BY s.key COLLATE BINARY LIMIT ?4",
        plugin, version, key, static_cast<std::int64_t>(maxKeys) + 1);
}
} /* namespace tone_ferry::core::data */
