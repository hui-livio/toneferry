module;

#include <cerrno>
#include <fcntl.h>
#include <sqlite3.h>
#include <sys/stat.h>
#include <unistd.h>

module ToneFerry.Core.Data;

import std;
import :InitialMigration;
import :SettingsRows;
import :PluginStorageRows;
import ToneFerry.Core.Domain;

namespace tone_ferry::core::data
{
namespace
{
using domain::ErrorCode;
using domain::Result;
using Database  = std::unique_ptr<sqlite3, decltype(&sqlite3_close)>;
using Statement = std::unique_ptr<sqlite3_stmt, decltype(&sqlite3_finalize)>;

constexpr auto kDataDirectoryMode{S_IRWXU};
constexpr auto kDataFileMode{S_IRUSR | S_IWUSR};
constexpr auto kPermissionBits{S_ISUID | S_ISGID | S_ISVTX | S_IRWXU | S_IRWXG | S_IRWXO};

std::unexpected<domain::ServiceError> failure(ErrorCode code, const char* message)
{
    domain::ServiceError error{};
    error.code_       = code;
    error.messageKey_ = message;
    error.retryable_  = code == ErrorCode::Busy;
    return std::unexpected{std::move(error)};
}

std::unexpected<domain::ServiceError> sqlite_failure(int code, const char* message)
{
    switch (code & 0xff)
    {
    case SQLITE_CORRUPT:
    case SQLITE_NOTADB:
        return failure(ErrorCode::IntegrityFailure, message);
    case SQLITE_BUSY:
    case SQLITE_LOCKED:
        return failure(ErrorCode::Busy, message);
    default:
        return failure(ErrorCode::StorageFailure, message);
    }
}

Result<void> prepare_directory(const std::filesystem::path& directory)
{
    std::error_code error;
    std::filesystem::create_directories(directory.parent_path(), error);
    if (error)
    {
        return failure(ErrorCode::StorageFailure, "database.createDirectory");
    }
    if (::mkdir(directory.c_str(), kDataDirectoryMode) == 0)
    {
        /* en: Normalize the new private directory if umask or an inherited setgid bit changed its mode.
           zh_CN: 若 umask 或继承的 setgid 位改变了新建私有目录的权限，则恢复约定权限。 */
        if (::chmod(directory.c_str(), kDataDirectoryMode) != 0)
        {
            return failure(ErrorCode::StorageFailure, "database.setDirectoryPermissions");
        }
    }
    else if (errno != EEXIST)
    {
        return failure(ErrorCode::StorageFailure, "database.createDirectory");
    }
    struct stat info{};
    if (::lstat(directory.c_str(), &info) != 0)
    {
        return failure(ErrorCode::StorageFailure, "database.statDirectory");
    }
    if (!S_ISDIR(info.st_mode) || info.st_uid != ::geteuid() || (info.st_mode & kPermissionBits) != kDataDirectoryMode)
    {
        return failure(ErrorCode::Forbidden, "database.directoryPermissions");
    }
    return {};
}

Result<std::optional<off_t>> private_file_size(const std::filesystem::path& path)
{
    struct stat info{};
    if (::lstat(path.c_str(), &info) != 0)
    {
        if (errno == ENOENT)
        {
            return std::nullopt;
        }
        return failure(ErrorCode::StorageFailure, "database.statFile");
    }
    if (!S_ISREG(info.st_mode) || info.st_uid != ::geteuid() || info.st_nlink != 1 ||
        (info.st_mode & kPermissionBits) != kDataFileMode)
    {
        return failure(ErrorCode::Forbidden, "database.filePermissions");
    }
    return info.st_size;
}

Result<void> prepare_database_file(const std::filesystem::path& path)
{
    const auto mainFile{private_file_size(path)};
    if (!mainFile)
    {
        return std::unexpected{mainFile.error()};
    }
    /* en: Without a valid main file, opening SQLite could overwrite sidecars still needed for recovery.
       zh_CN: 主库缺失或为空时，打开 SQLite 可能覆盖恢复所需的辅助文件。 */
    for (const auto* suffix : {"-wal", "-shm", "-journal"})
    {
        const auto sidecar{private_file_size(path.string() + suffix)};
        if (!sidecar)
        {
            return std::unexpected{sidecar.error()};
        }
        if (*sidecar && mainFile->value_or(0) == 0)
        {
            return failure(ErrorCode::IntegrityFailure, "database.orphanedSidecar");
        }
    }
    if (*mainFile)
    {
        return {};
    }

    /* en: Set private mode at creation, before SQLite opens the database or creates sidecars.
       zh_CN: 在 SQLite 打开数据库或创建辅助文件之前，以私有权限创建文件。 */
    const int fd{::open(path.c_str(), O_WRONLY | O_CREAT | O_EXCL | O_CLOEXEC, kDataFileMode)};
    if (fd < 0)
    {
        return failure(ErrorCode::StorageFailure, "database.createFile");
    }
    const auto permissionResult{::fchmod(fd, kDataFileMode)};
    const auto closeResult{::close(fd)};
    if (permissionResult != 0 || closeResult != 0)
    {
        return failure(ErrorCode::StorageFailure, "database.prepareNewFile");
    }
    return {};
}

Result<Database> connect(const char* name, int flags)
{
    sqlite3*   raw{};
    const auto code{sqlite3_open_v2(name, &raw, flags, nullptr)};
    Database   db{raw, sqlite3_close};
    if (code != SQLITE_OK)
    {
        return sqlite_failure(code, "database.open");
    }
    return db;
}

Result<void> execute(sqlite3* db, const char* sql, const char* message)
{
    const auto code{sqlite3_exec(db, sql, nullptr, nullptr, nullptr)};
    return code == SQLITE_OK ? Result<void>{} : sqlite_failure(code, message);
}

Result<Statement> prepare(sqlite3* db, const char* sql, const char* message)
{
    sqlite3_stmt* raw{};
    const auto    code{sqlite3_prepare_v2(db, sql, -1, &raw, nullptr)};
    Statement     statement{raw, sqlite3_finalize};
    if (code != SQLITE_OK)
    {
        return sqlite_failure(code, message);
    }
    return statement;
}

std::string_view text_column(sqlite3_stmt* statement)
{
    const auto* text{sqlite3_column_text(statement, 0)};
    if (!text)
    {
        return {};
    }
    return {reinterpret_cast<const char*>(text), static_cast<std::size_t>(sqlite3_column_bytes(statement, 0))};
}

Result<bool> matches(sqlite3* db, const char* sql, std::string_view expected, const char* message)
{
    auto prepared{prepare(db, sql, message)};
    if (!prepared)
    {
        return std::unexpected{std::move(prepared.error())};
    }
    auto* statement{prepared->get()};
    auto  code{sqlite3_step(statement)};
    if (code == SQLITE_ROW)
    {
        if (text_column(statement) != expected)
        {
            return false;
        }
        code = sqlite3_step(statement);
        if (code == SQLITE_DONE)
        {
            return true;
        }
    }
    if (code == SQLITE_ROW || code == SQLITE_DONE)
    {
        return false;
    }
    return sqlite_failure(code, message);
}

Result<void> require_match(sqlite3* db, const char* sql, std::string_view expected, ErrorCode code, const char* message)
{
    auto matched{matches(db, sql, expected, message)};
    if (!matched)
    {
        return std::unexpected{std::move(matched.error())};
    }
    return *matched ? Result<void>{} : failure(code, message);
}

Result<void> configure_connection(sqlite3* db)
{
    constexpr auto kPragmas{"PRAGMA busy_timeout=3000; PRAGMA foreign_keys=ON; PRAGMA synchronous=FULL; "
                            "PRAGMA temp_store=MEMORY; PRAGMA trusted_schema=OFF;"};
    if (auto configured{execute(db, kPragmas, "database.configureConnection")}; !configured)
    {
        return configured;
    }
    return require_match(
        db,
        "SELECT foreign_keys=1 AND synchronous=2 AND timeout=3000 AND temp_store=2 AND trusted_schema=0 "
        "FROM pragma_foreign_keys(), pragma_synchronous(), pragma_busy_timeout(), "
        "pragma_temp_store(), pragma_trusted_schema()",
        "1", ErrorCode::StorageFailure, "database.configureConnection");
}

Result<void> check_health(sqlite3* db)
{
    if (auto quick{
            require_match(db, "PRAGMA main.quick_check", "ok", ErrorCode::IntegrityFailure, "database.quickCheck")};
        !quick)
    {
        return quick;
    }
    return require_match(db, "SELECT NOT EXISTS (SELECT 1 FROM pragma_foreign_key_check)", "1",
                         ErrorCode::IntegrityFailure, "database.foreignKeyCheck");
}

Result<void> verify_schema(sqlite3* db)
{
    /* en: Compare the stored definitions to what this SQLite runtime creates from the embedded migration.
       zh_CN: 将已有定义与当前 SQLite 运行时执行内嵌迁移后创建的定义比对。 */
    auto reference{connect(":memory:", SQLITE_OPEN_READWRITE | SQLITE_OPEN_CREATE)};
    if (!reference)
    {
        return std::unexpected{std::move(reference.error())};
    }
    if (auto created{execute(reference->get(), kInitialSql, "database.referenceSchema")}; !created)
    {
        return created;
    }
    constexpr auto kDefinitions{"SELECT sql FROM main.sqlite_schema "
                                "WHERE sql IS NOT NULL AND substr(name,1,7)<>'sqlite_' ORDER BY name"};
    auto           expected{prepare(reference->get(), kDefinitions, "database.referenceSchema")};
    auto           actual{prepare(db, kDefinitions, "database.schema")};
    if (!expected)
    {
        return std::unexpected{std::move(expected.error())};
    }
    if (!actual)
    {
        return std::unexpected{std::move(actual.error())};
    }
    for (;;)
    {
        const auto expectedCode{sqlite3_step(expected->get())};
        const auto actualCode{sqlite3_step(actual->get())};
        if (expectedCode != SQLITE_ROW && expectedCode != SQLITE_DONE)
        {
            return sqlite_failure(expectedCode, "database.referenceSchema");
        }
        if (actualCode != SQLITE_ROW && actualCode != SQLITE_DONE)
        {
            return sqlite_failure(actualCode, "database.schema");
        }
        if (expectedCode != actualCode ||
            (actualCode == SQLITE_ROW && text_column(expected->get()) != text_column(actual->get())))
        {
            return failure(ErrorCode::IntegrityFailure, "database.schema");
        }
        if (actualCode == SQLITE_DONE)
        {
            return {};
        }
    }
}

Result<void> verify_existing(sqlite3* db)
{
    if (auto schema{verify_schema(db)}; !schema)
    {
        return schema;
    }
    const auto historySql{std::format("SELECT count(*)=1 AND coalesce(min(version=1 AND name='0001_initial.sql' "
                                      "AND checksum='{}'), 0) FROM schema_migrations",
                                      kInitialChecksum)};
    if (auto history{
            require_match(db, historySql.c_str(), "1", ErrorCode::IntegrityFailure, "database.migrationHistory")};
        !history)
    {
        return history;
    }
    return check_health(db);
}

Result<void> record_migration(sqlite3* db)
{
    auto statement{prepare(db, "INSERT INTO schema_migrations VALUES (1, '0001_initial.sql', ?1, ?2, ?3)",
                           "database.recordMigration")};
    if (!statement)
    {
        return std::unexpected{std::move(statement.error())};
    }
    const auto version{domain::project_version()};
    const auto now{
        std::chrono::duration_cast<std::chrono::milliseconds>(std::chrono::system_clock::now().time_since_epoch())
            .count()};
    auto* row{statement->get()};
    for (const auto code :
         {sqlite3_bind_text(row, 1, kInitialChecksum, -1, SQLITE_STATIC), sqlite3_bind_int64(row, 2, now),
          sqlite3_bind_text64(row, 3, version.data(), version.size(), SQLITE_STATIC, SQLITE_UTF8)})
    {
        if (code != SQLITE_OK)
        {
            return sqlite_failure(code, "database.bindMigration");
        }
    }
    const auto code{sqlite3_step(row)};
    return code == SQLITE_DONE ? Result<void>{} : sqlite_failure(code, "database.recordMigration");
}

Result<void> initialize(sqlite3* db)
{
    /* en: SQLite can fall back to read-only even when the caller requests read-write access.
       zh_CN: 即使请求读写访问，SQLite 也可能回退到只读。 */
    if (sqlite3_db_readonly(db, "main") != 0)
    {
        return failure(ErrorCode::StorageFailure, "database.readOnly");
    }
    if (auto configured{configure_connection(db)}; !configured)
    {
        return configured;
    }
    constexpr auto kEmptySchema{
        "SELECT application_id=0 AND user_version=0 AND NOT EXISTS (SELECT 1 FROM main.sqlite_schema) "
        "FROM pragma_application_id(), pragma_user_version()"};
    auto empty{matches(db, kEmptySchema, "1", "database.schema")};
    if (!empty)
    {
        return std::unexpected{std::move(empty.error())};
    }
    /* en: Reject unrecognized databases before changing their persistent journal mode.
       zh_CN: 在改变持久化日志模式之前拒绝无法识别的数据库。 */
    if (!*empty)
    {
        if (auto verified{verify_existing(db)}; !verified)
        {
            return verified;
        }
    }
    if (auto wal{require_match(db, "PRAGMA journal_mode=WAL", "wal", ErrorCode::StorageFailure, "database.enableWal")};
        !wal || !*empty)
    {
        return wal;
    }

    /* en: The caller exclusively owns the connection until success. Closing it rolls back any unfinished
       transaction, including DDL and the migration record. Recheck emptiness after the write lock.
       zh_CN: 初始化成功前连接由调用方独占。关闭连接会回滚未完成的事务，包括 DDL 和迁移记录。取得写锁后复查是否空库。 */
    if (auto begun{execute(db, "BEGIN IMMEDIATE", "database.beginMigration")}; !begun)
    {
        return begun;
    }
    empty = matches(db, kEmptySchema, "1", "database.schema");
    if (!empty)
    {
        return std::unexpected{std::move(empty.error())};
    }
    if (*empty)
    {
        if (auto migrated{execute(db, kInitialSql, "database.initialMigration")}; !migrated)
        {
            return migrated;
        }
        if (auto recorded{record_migration(db)}; !recorded)
        {
            return recorded;
        }
    }
    if (auto verified{verify_existing(db)}; !verified)
    {
        return verified;
    }
    return execute(db, "COMMIT", "database.commitMigration");
}
constexpr char kFontScaleKey[]{"appearance.fontScale"};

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
        if (row.key != kFontScaleKey)
        {
            continue;
        }
        /* en: Only the five integer tokens are valid, optionally surrounded by JSON whitespace. Do not coerce
           strings, decimals, embedded NULs or noncanonical leading zeros to a supported percentage.
           zh_CN: 仅接受五个整数字面量，前后可有 JSON 空白。禁止将字符串、小数、内嵌 NUL 或前导零转为有效百分比。 */
        const std::string_view     json{row.value_json};
        constexpr std::string_view kWhitespace{" \t\r\n"};
        const auto                 first{json.find_first_not_of(kWhitespace)};
        if (first == json.npos || json.find_last_not_of(kWhitespace) - first != 2)
        {
            return failure(ErrorCode::StorageFailure, "settings.fontScale");
        }
        const auto token{json.substr(first, 3)};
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
    return FontScaleSnapshot{percent, next};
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

enum class TransactionMode
{
    Read,
    Write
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
    if (auto begun{execute(db.get(), mode == TransactionMode::Write ? "BEGIN IMMEDIATE" : "BEGIN", "database.begin")};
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
            return std::unexpected{std::move(committed.error())};
        }
    }
    return result;
}
} /* namespace */

struct DatabaseService::Impl
{
    Database db_;
};

DatabaseService::DatabaseService(std::unique_ptr<Impl> impl) : impl_{std::move(impl)}
{
}
DatabaseService::~DatabaseService() = default;

Result<std::unique_ptr<DatabaseService>> DatabaseService::open(const std::filesystem::path& dataDirectory)
{
    const auto directory{dataDirectory.has_filename() ? dataDirectory : dataDirectory.parent_path()};
    if (!directory.is_absolute() || !directory.has_filename() || directory.filename() == "." ||
        directory.filename() == ".." || directory.native().find('\0') != std::string::npos)
    {
        return failure(ErrorCode::InvalidArgument, "database.dataDirectory");
    }
    if (auto prepared{prepare_directory(directory)}; !prepared)
    {
        return std::unexpected{std::move(prepared.error())};
    }
    /* en: XDG ancestors may be symlinks. Keep the private directory and database checks on their own entries.
       zh_CN: XDG 父目录可以是符号链接。专用目录与数据库仍须检查各自的目录项。 */
    std::error_code error;
    const auto      parent{std::filesystem::canonical(directory.parent_path(), error)};
    if (error)
    {
        return failure(ErrorCode::StorageFailure, "database.resolveDirectory");
    }
    const auto path{parent / directory.filename() / "toneferry.db"};
    if (auto prepared{prepare_database_file(path)}; !prepared)
    {
        return std::unexpected{std::move(prepared.error())};
    }
    auto db{connect(path.c_str(), SQLITE_OPEN_READWRITE | SQLITE_OPEN_NOFOLLOW)};
    if (!db)
    {
        return std::unexpected{std::move(db.error())};
    }
    if (auto initialized{initialize(db->get())}; !initialized)
    {
        return std::unexpected{std::move(initialized.error())};
    }
    return std::unique_ptr<DatabaseService>{new DatabaseService{std::make_unique<Impl>(std::move(*db))}};
}

Result<void> DatabaseService::health() const
{
    if (!impl_->db_)
    {
        return failure(ErrorCode::StorageFailure, "database.unusable");
    }
    return check_health(impl_->db_.get());
}

Result<void> DatabaseService::checkpoint(domain::SteadyTimePoint deadline)
{
    if (domain::SteadyTimePoint::clock::now() >= deadline)
        return failure(ErrorCode::DeadlineExceeded, "database.checkpointDeadline");
    if (!impl_->db_)
        return failure(ErrorCode::StorageFailure, "database.unusable");
    /* en: PASSIVE never waits for readers, but SQLITE_OK alone does not mean that all frames were copied.
       zh_CN: PASSIVE 不等待读者；即使返回 SQLITE_OK，也要比较帧数才能确认全部写回。 */
    int        frames{-1};
    int        copied{-1};
    const auto code{sqlite3_wal_checkpoint_v2(impl_->db_.get(), "main", SQLITE_CHECKPOINT_PASSIVE, &frames, &copied)};
    if (code != SQLITE_OK)
        return sqlite_failure(code, "database.checkpoint");
    if (domain::SteadyTimePoint::clock::now() >= deadline)
        return failure(ErrorCode::DeadlineExceeded, "database.checkpointDeadline");
    if (frames < 0 || copied < 0)
        return failure(ErrorCode::StorageFailure, "database.checkpointUnavailable");
    if (copied < frames)
        return failure(ErrorCode::Busy, "database.checkpointIncomplete");
    return {};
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

Result<StorageValue> DatabaseService::get_plugin_storage(const PluginStorageScope& scope, std::string_view key) const
{
    return transact(impl_->db_, TransactionMode::Read, [&](sqlite3* db) -> Result<StorageValue> {
        auto rows{checked_storage(db, scope, key)};
        if (!rows)
            return std::unexpected{std::move(rows.error())};
        for (auto& row : *rows)
        {
            if (auto& value{std::get<2>(row)}; value)
                return std::move(value);
        }
        return StorageValue{};
    });
}

Result<std::vector<std::string>> DatabaseService::list_plugin_storage(const PluginStorageScope& scope,
                                                                      std::string_view          prefix) const
{
    return transact(impl_->db_, TransactionMode::Read, [&](sqlite3* db) -> Result<std::vector<std::string>> {
        auto rows{checked_storage(db, scope)};
        if (!rows)
            return std::unexpected{std::move(rows.error())};
        std::vector<std::string> keys;
        for (auto& row : *rows)
        {
            if (auto& key{std::get<0>(row)}; key && key->starts_with(prefix))
                keys.push_back(std::move(*key));
        }
        return keys;
    });
}

Result<void> DatabaseService::apply_plugin_storage(const PluginStorageScope&            scope,
                                                   std::span<const PluginStorageChange> changes)
{
    return transact(impl_->db_, TransactionMode::Write, [&](sqlite3* db) -> Result<void> {
        const auto initial{checked_storage(db, scope)};
        if (!initial)
            return std::unexpected{initial.error()};
        /* en: Views borrow the initial snapshot or input batch for this transaction. A missing key permits a
           zero-row delete; a silently ignored delete of an existing key must abort the batch.
           zh_CN: 视图在事务内借用初始快照或输入批次。缺键允许删除零行，已有键的删除若被静默忽略则须回滚整批。 */
        std::set<std::string_view> keys;
        for (const auto& row : *initial)
            if (const auto& key{std::get<0>(row)}; key)
                keys.insert(*key);
        for (const auto& change : changes)
        {
            const bool existed{keys.contains(change.key_)};
            if (auto written{change_storage(db, scope, change, existed)}; !written)
                return written;
            if (change.value_)
                keys.insert(change.key_);
            else
                keys.erase(change.key_);
        }
        /* en: Check actual final occupancy, not the sum of requests: overwrites, deletes and repeated keys count once.
           zh_CN: 核对最终实际占用而非请求大小之和，使覆盖、删除和重复键按最终结果计费。 */
        if (auto rows{checked_storage(db, scope)}; !rows)
            return std::unexpected{std::move(rows.error())};
        return {};
    });
}

} /* namespace tone_ferry::core::data */
