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
import :InitialMigration;
import :SettingsRows;
import :PluginStorageRows;
import :LocalQueueRows;
import :LocalAssetRows;
import :LocalLibraryRows;
import ToneFerry.Core.Domain;

namespace tone_ferry::core::data
{
namespace
{
using domain::ErrorCode;
using domain::Result;
using Database  = std::unique_ptr<sqlite3, decltype(&sqlite3_close)>;
using Statement = std::unique_ptr<sqlite3_stmt, decltype(&sqlite3_finalize)>;
using Backup    = std::unique_ptr<sqlite3_backup, decltype(&sqlite3_backup_finish)>;

constexpr int  kBusyTimeoutMs{3000};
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

Result<void> verify_private_directory(const std::filesystem::path& directory)
{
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

struct RemovePath
{
    std::filesystem::path path_;

    ~RemovePath()
    {
        for (const auto* suffix : {"", "-wal", "-shm", "-journal"})
        {
            const auto path{path_.string() + suffix};
            ::unlink(path.c_str());
        }
    }
};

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
    if (const auto code{sqlite3_busy_timeout(db, kBusyTimeoutMs)}; code != SQLITE_OK)
        return sqlite_failure(code, "database.configureConnection");
    constexpr auto kPragmas{"PRAGMA foreign_keys=ON; PRAGMA synchronous=FULL; "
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

Result<void> check_foreign_keys(sqlite3* db)
{
    return require_match(db, "SELECT NOT EXISTS (SELECT 1 FROM pragma_foreign_key_check)", "1",
                         ErrorCode::IntegrityFailure, "database.foreignKeyCheck");
}

Result<void> check_quick(sqlite3* db)
{
    return require_match(db, "PRAGMA main.quick_check", "ok", ErrorCode::IntegrityFailure, "database.quickCheck");
}

Result<void> check_integrity(sqlite3* db)
{
    return require_match(db, "PRAGMA main.integrity_check", "ok", ErrorCode::IntegrityFailure,
                         "database.integrityCheck");
}

Result<void> check_health(sqlite3* db)
{
    if (auto quick{check_quick(db)}; !quick)
    {
        return quick;
    }
    return check_foreign_keys(db);
}

class ScopedHealthCallbacks
{
public:
    ScopedHealthCallbacks(sqlite3& db, const domain::OperationContext& context, std::stop_token stop) noexcept
        : db_{db}, context_{context}, stop_{std::move(stop)}
    {
        /* en: Keep the callbacks scoped to the read-only check so later writes keep their original SQLite policy.
           zh_CN: 回调只在只读检查期间生效，后续写入继续采用原有 SQLite 策略。 */
        sqlite3_progress_handler(
            &db_, 1024,
            [](void* self) noexcept -> int {
                return static_cast<ScopedHealthCallbacks*>(self)->interrupted(domain::SteadyTimePoint::clock::now());
            },
            this);
        sqlite3_busy_handler(
            &db_,
            [](void* self, int retries) noexcept -> int {
                return static_cast<ScopedHealthCallbacks*>(self)->wait_for_lock(retries);
            },
            this);
    }

    ~ScopedHealthCallbacks()
    {
        sqlite3_progress_handler(&db_, 0, nullptr, nullptr);
        sqlite3_busy_timeout(&db_, kBusyTimeoutMs);
    }

    ScopedHealthCallbacks(const ScopedHealthCallbacks&)            = delete;
    ScopedHealthCallbacks& operator=(const ScopedHealthCallbacks&) = delete;

private:
    bool interrupted(domain::SteadyTimePoint now) const noexcept
    {
        return stop_.stop_requested() || context_.cancellation_.is_cancelled() || now >= context_.deadline_;
    }

    bool wait_for_lock(int retries) noexcept
    {
        using namespace std::chrono;
        const auto now{domain::SteadyTimePoint::clock::now()};
        if (retries == 0)
            busyUntil_ = std::min(context_.deadline_, now + milliseconds{kBusyTimeoutMs});
        if (interrupted(now) || now >= busyUntil_)
            return false;
        /* en: Check stop between short waits rather than sleeping through the connection's normal busy timeout.
           zh_CN: 在短间隔等待之间检查停止请求，避免一次等待耗尽连接默认的锁等待时限。 */
        const auto delay{std::min(milliseconds{10}, ceil<milliseconds>(busyUntil_ - now))};
        sqlite3_sleep(static_cast<int>(delay.count()));
        return !interrupted(domain::SteadyTimePoint::clock::now());
    }

    sqlite3&                        db_;
    const domain::OperationContext& context_;
    std::stop_token                 stop_;
    domain::SteadyTimePoint         busyUntil_{};
};

Result<void> verify_existing(sqlite3* db);
Result<FontScaleSnapshot> read_font_scale(sqlite3* db);

Result<void> validate_backup(sqlite3* db)
{
    if (auto schema{verify_existing(db)}; !schema)
    {
        return schema;
    }
    if (auto integrity{check_integrity(db)}; !integrity)
    {
        return integrity;
    }
    if (auto settings{read_font_scale(db)}; !settings)
    {
        return std::unexpected{std::move(settings.error())};
    }
    return check_foreign_keys(db);
}

Result<void> copy_database(sqlite3* source, sqlite3* destination, const char* message)
{
    if (auto configured{configure_connection(destination)}; !configured)
    {
        return configured;
    }
    Backup backup{sqlite3_backup_init(destination, "main", source, "main"), sqlite3_backup_finish};
    if (!backup)
    {
        return sqlite_failure(sqlite3_errcode(destination), message);
    }
    const auto stepCode{sqlite3_backup_step(backup.get(), -1)};
    const auto finishCode{sqlite3_backup_finish(backup.release())};
    if (stepCode != SQLITE_DONE)
    {
        return sqlite_failure(stepCode, message);
    }
    return finishCode == SQLITE_OK ? Result<void>{} : sqlite_failure(finishCode, message);
}

Result<std::filesystem::path> create_staging_file(const std::filesystem::path& directory, const char* pattern)
{
    auto      name{(directory / pattern).string()};
    const int descriptor{::mkstemp(name.data())};
    if (descriptor < 0)
    {
        return failure(ErrorCode::StorageFailure, "database.createStagingFile");
    }
    const auto modeResult{::fchmod(descriptor, kDataFileMode)};
    const auto closeResult{::close(descriptor)};
    if (modeResult != 0 || closeResult != 0)
    {
        ::unlink(name.c_str());
        return failure(ErrorCode::StorageFailure, "database.prepareStagingFile");
    }
    return std::filesystem::path{std::move(name)};
}

Result<void> publish_new_file(const std::filesystem::path& staging, const std::filesystem::path& destination)
{
    if (::syscall(SYS_renameat2, AT_FDCWD, staging.c_str(), AT_FDCWD, destination.c_str(), RENAME_NOREPLACE) != 0)
    {
        return errno == EEXIST ? failure(ErrorCode::Conflict, "database.destinationExists")
                               : failure(ErrorCode::StorageFailure, "database.publishFile");
    }
    const int directory{::open(destination.parent_path().c_str(), O_RDONLY | O_DIRECTORY | O_CLOEXEC)};
    if (directory < 0)
    {
        ::unlink(destination.c_str());
        return failure(ErrorCode::StorageFailure, "database.publishFile");
    }
    const auto syncResult{::fsync(directory)};
    const auto closeResult{::close(directory)};
    if (syncResult != 0 || closeResult != 0)
    {
        ::unlink(destination.c_str());
        return failure(ErrorCode::StorageFailure, "database.publishFile");
    }
    return {};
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
    return check_quick(db);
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

Result<void> recover_local_current(Database& connection);

Result<void> initialize(Database& connection)
{
    auto* db{connection.get()};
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
        if (auto recovered{recover_local_current(connection)}; !recovered)
        {
            return recovered;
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
    if (auto keys{check_foreign_keys(db)}; !keys)
    {
        return keys;
    }
    return execute(db, "COMMIT", "database.commitMigration");
}

constexpr char                            kFontScaleKey[]{"appearance.fontScale"};
constexpr char                            kThemeKey[]{"appearance.theme"};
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

Result<domain::LocalLibrarySnapshot> read_local_library(sqlite3* db)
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
        auto rows{read_local_library_rows(db, entries == &snapshot.favorites_)};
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
} /* namespace */

struct DatabaseService::Impl
{
    Database              db_;
    std::filesystem::path path_;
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
    if (auto initialized{initialize(*db)}; !initialized)
    {
        return std::unexpected{std::move(initialized.error())};
    }
    return std::unique_ptr<DatabaseService>{
        new DatabaseService{std::make_unique<Impl>(std::move(*db), std::filesystem::path{path})}};
}

Result<void> DatabaseService::health() const
{
    if (!impl_->db_)
    {
        return failure(ErrorCode::StorageFailure, "database.unusable");
    }
    return check_health(impl_->db_.get());
}

Result<void> DatabaseService::health(const domain::OperationContext& context, std::stop_token stop) const
{
    if (!impl_->db_)
        return failure(ErrorCode::StorageFailure, "database.unusable");
    const auto active{[&]() -> Result<void> {
        if (stop.stop_requested())
            return std::unexpected(domain::ServiceError{.code_        = ErrorCode::Cancelled,
                                                        .messageKey_  = "operation.cancelled",
                                                        .provider_    = context.provider_,
                                                        .operation_   = context.operationId_,
                                                        .safeDetails_ = {}});
        return context.check_active(domain::SteadyTimePoint::clock::now());
    }};
    if (auto ready{active()}; !ready)
        return ready;

    const ScopedHealthCallbacks callbacks{*impl_->db_, context, stop};
    for (auto check : {check_quick, check_foreign_keys})
    {
        auto result{check(impl_->db_.get())};
        /* en: This read-only operation has no committed effect to reconcile after interruption.
           zh_CN: 此只读操作没有已提交的副作用，中断后无需对账。 */
        if (auto ready{active()}; !ready)
            return ready;
        if (!result)
            return result;
    }
    return {};
}

Result<std::filesystem::path> DatabaseService::create_backup()
{
    if (!impl_->db_)
    {
        return failure(ErrorCode::StorageFailure, "database.unusable");
    }
    if (auto healthy{validate_backup(impl_->db_.get())}; !healthy)
    {
        return std::unexpected{std::move(healthy.error())};
    }

    const auto backupDirectory{impl_->path_.parent_path() / "backups"};
    if (auto prepared{prepare_directory(backupDirectory)}; !prepared)
    {
        return std::unexpected{std::move(prepared.error())};
    }
    auto staging{create_staging_file(backupDirectory, ".toneferry-backup-XXXXXX")};
    if (!staging)
    {
        return std::unexpected{std::move(staging.error())};
    }
    const RemovePath removeStaging{*staging};
    auto             destination{connect(staging->c_str(), SQLITE_OPEN_READWRITE | SQLITE_OPEN_NOFOLLOW)};
    if (!destination)
    {
        return std::unexpected{std::move(destination.error())};
    }
    if (auto copied{copy_database(impl_->db_.get(), destination->get(), "database.backup")}; !copied)
    {
        return std::unexpected{std::move(copied.error())};
    }
    destination->reset();
    auto verified{connect(staging->c_str(), SQLITE_OPEN_READWRITE | SQLITE_OPEN_NOFOLLOW)};
    if (!verified)
    {
        return std::unexpected{std::move(verified.error())};
    }
    if (auto healthy{validate_backup(verified->get())}; !healthy)
    {
        return std::unexpected{std::move(healthy.error())};
    }
    verified->reset();

    const auto timestamp{
        std::chrono::duration_cast<std::chrono::milliseconds>(std::chrono::system_clock::now().time_since_epoch())
            .count()};
    for (unsigned int sequence{}; sequence < 100; ++sequence)
    {
        const auto name{std::format("toneferry-{}-{}-{}.db", timestamp, ::getpid(), sequence)};
        const auto path{backupDirectory / name};
        if (auto published{publish_new_file(*staging, path)}; published)
        {
            return path;
        }
        else if (published.error().code_ != ErrorCode::Conflict)
        {
            return std::unexpected{std::move(published.error())};
        }
    }
    return failure(ErrorCode::Conflict, "database.backupNameExhausted");
}

Result<void> DatabaseService::restore_backup(const std::filesystem::path& backup,
                                             const std::filesystem::path& destination)
{
    if (!backup.is_absolute() || !destination.is_absolute() || backup.native().contains('\0') ||
        destination.native().contains('\0') || backup == destination || !destination.has_filename())
    {
        return failure(ErrorCode::InvalidArgument, "database.restorePath");
    }
    if (auto privateFile{private_file_size(backup)}; !privateFile)
    {
        return std::unexpected{privateFile.error()};
    }
    if (auto privateDirectory{verify_private_directory(backup.parent_path())}; !privateDirectory)
    {
        return privateDirectory;
    }
    for (const auto* suffix : {"-wal", "-shm", "-journal"})
    {
        const auto sidecar{private_file_size(backup.string() + suffix)};
        if (!sidecar)
        {
            return std::unexpected{sidecar.error()};
        }
        /* en: SQLite may ignore a malformed WAL or journal; never restore a snapshot whose pages it could omit.
           zh_CN: SQLite 可能忽略格式错误的 WAL 或 journal；拒绝恢复可能缺页的快照。 */
        if (*sidecar && **sidecar > 0 && std::string_view{suffix} != "-shm")
        {
            return failure(ErrorCode::IntegrityFailure, "database.backupHasPendingJournal");
        }
    }
    if (auto privateDirectory{verify_private_directory(destination.parent_path())}; !privateDirectory)
    {
        return privateDirectory;
    }
    struct stat existing{};
    if (::lstat(destination.c_str(), &existing) == 0)
    {
        return failure(ErrorCode::Conflict, "database.destinationExists");
    }
    if (errno != ENOENT)
    {
        return failure(ErrorCode::StorageFailure, "database.statDestination");
    }
    for (const auto* suffix : {"-wal", "-shm", "-journal"})
    {
        const auto sidecar{private_file_size(destination.string() + suffix)};
        if (!sidecar)
        {
            return std::unexpected{sidecar.error()};
        }
        if (*sidecar)
        {
            return failure(ErrorCode::Conflict, "database.destinationSidecarExists");
        }
    }

    auto source{connect(backup.c_str(), SQLITE_OPEN_READONLY | SQLITE_OPEN_NOFOLLOW)};
    if (!source)
    {
        return std::unexpected{std::move(source.error())};
    }
    if (auto configured{configure_connection(source->get())}; !configured)
    {
        return configured;
    }
    if (auto healthy{validate_backup(source->get())}; !healthy)
    {
        return healthy;
    }
    auto staging{create_staging_file(destination.parent_path(), ".toneferry-restore-XXXXXX")};
    if (!staging)
    {
        return std::unexpected{std::move(staging.error())};
    }
    const RemovePath removeStaging{*staging};
    auto             restored{connect(staging->c_str(), SQLITE_OPEN_READWRITE | SQLITE_OPEN_NOFOLLOW)};
    if (!restored)
    {
        return std::unexpected{std::move(restored.error())};
    }
    if (auto copied{copy_database(source->get(), restored->get(), "database.restore")}; !copied)
    {
        return copied;
    }
    restored->reset();
    source->reset();
    auto verified{connect(staging->c_str(), SQLITE_OPEN_READWRITE | SQLITE_OPEN_NOFOLLOW)};
    if (!verified)
    {
        return std::unexpected{std::move(verified.error())};
    }
    if (auto healthy{validate_backup(verified->get())}; !healthy)
    {
        return healthy;
    }
    verified->reset();
    return publish_new_file(*staging, destination);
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
        /* en: Check the shared revision under the write lock; both keys commit or roll back together.
           zh_CN: 在写锁内核对共享修订号；两个键一起提交或回滚。 */
        for (const auto [key, json] : {
                 std::pair{kThemeKey,  kThemes[theme] },
                 std::pair{kMotionKey, kMotion[motion]}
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

Result<domain::LocalLibrarySnapshot> DatabaseService::load_local_library() const
{
    return transact(impl_->db_, TransactionMode::Read, read_local_library);
}

Result<domain::LocalLibrarySnapshot> DatabaseService::set_local_favorite(domain::TrackId track, bool favorite)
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
        return read_local_library(db);
    });
}

Result<domain::LocalLibrarySnapshot> DatabaseService::set_play_history_enabled(bool         enabled,
                                                                               std::int64_t expectedRevision)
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
        return read_local_library(db);
    });
}

Result<domain::LocalLibrarySnapshot> DatabaseService::clear_play_history()
{
    return transact(impl_->db_, TransactionMode::Write, [](sqlite3* db) -> Result<domain::LocalLibrarySnapshot> {
        if (auto cleared{execute(db, "DELETE FROM play_history", "library.clear")}; !cleared)
            return std::unexpected{std::move(cleared.error())};
        return read_local_library(db);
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

Result<LocalQueueSnapshot> DatabaseService::load_local_queue() const
{
    return transact(impl_->db_, TransactionMode::Read, [](sqlite3* db) -> Result<LocalQueueSnapshot> {
        auto queue{read_local_queue(db)};
        if (!queue)
            return std::unexpected{std::move(queue.error())};
        return std::move(queue->snapshot_);
    });
}

namespace
{
/* en: Clear old ranks before assigning a permutation: SQLite enforces the unique index row by row.
 * zh_CN: 分配新排列前先清旧排名，因为 SQLite 逐行检查唯一索引。 */
Result<void> store_shuffle_order(sqlite3* db, std::span<const domain::QueueItemId> order)
{
    if (auto reset = edit_local_queue(db, "UPDATE queue_items SET shuffle_rank=NULL WHERE queue_id=?1"); !reset)
        return reset;
    std::int64_t rank{};
    for (const auto id : order)
        if (auto written =
                edit_local_queue(db, "UPDATE queue_items SET shuffle_rank=?3 WHERE queue_id=?1 AND item_id=?2",
                                 id.value().to_string(), rank++);
            !written)
            return written;
    return {};
}

std::vector<domain::QueueItemId> shuffle_order(const LocalQueueSnapshot& snapshot)
{
    auto items = snapshot.items_;
    std::ranges::sort(items, {}, &LocalQueueItem::shuffleRank_);
    return items | std::views::transform(&LocalQueueItem::id_) | std::ranges::to<std::vector>();
}
}  // namespace

Result<LocalQueueSnapshot> DatabaseService::update_local_playback_options(domain::PlaybackOptionsPatch patch,
                                                                          domain::AggregateRevision    expectedRevision,
                                                                          domain::SteadyTimePoint      deadline,
                                                                          domain::CancellationView     cancellation)
{
    return transact(impl_->db_, TransactionMode::Write, [&](sqlite3* db) -> Result<LocalQueueSnapshot> {
        if (auto active = check_queue_write(deadline, cancellation); !active)
            return std::unexpected{active.error()};
        auto before = read_local_queue(db);
        if (!before)
            return std::unexpected{before.error()};
        auto& snapshot = before->snapshot_;
        if (snapshot.revision_ != expectedRevision)
            return failure(ErrorCode::Conflict, "queue.conflict");
        const auto options = domain::apply_playback_options(snapshot.options_, patch);
        if (!options)
            return std::unexpected{options.error()};
        if (*options == snapshot.options_)
            return std::move(snapshot);
        const bool modeChange =
            options->repeat_ != snapshot.options_.repeat_ || options->shuffle_ != snapshot.options_.shuffle_;
        if (modeChange && expectedRevision >= std::numeric_limits<std::int64_t>::max())
            return failure(ErrorCode::StorageFailure, "queue.revisionOverflow");
        const auto next = expectedRevision + modeChange;
        const auto mode = options->repeat_ == domain::RepeatMode::All   ? "all"
                          : options->repeat_ == domain::RepeatMode::One ? "one"
                                                                        : "off";
        if (auto written = edit_local_queue(
                db,
                "INSERT INTO "
                "queue_state(queue_id,revision,repeat_mode,shuffle,volume,muted,last_nonzero_volume,updated_at) "
                "VALUES(?1,?2,?3,?4,?5,?6,?7,?8) ON CONFLICT(queue_id) DO UPDATE SET "
                "revision=excluded.revision,repeat_mode=excluded.repeat_mode,"
                "shuffle=excluded.shuffle,volume=excluded.volume,muted=excluded.muted,last_nonzero_volume=excluded."
                "last_nonzero_volume,updated_at=excluded.updated_at",
                next, std::string_view{mode}, options->shuffle_, options->volume_, options->muted_,
                options->lastNonzeroVolume_, wall_time_ms());
            !written)
            return std::unexpected{written.error()};
        if (options->shuffle_ != snapshot.options_.shuffle_)
        {
            std::vector<domain::QueueItemId> order;
            if (options->shuffle_)
            {
                order = snapshot.items_ | std::views::transform(&LocalQueueItem::id_) | std::ranges::to<std::vector>();
                auto first = order.begin();
                if (snapshot.current_)
                {
                    std::iter_swap(first, std::ranges::find(order, *snapshot.current_));
                    ++first;
                }
                std::mt19937 random{std::random_device{}()};
                std::shuffle(first, order.end(), random);
            }
            if (auto stored = store_shuffle_order(db, order); !stored)
                return std::unexpected{stored.error()};
        }
        auto saved = read_local_queue(db);
        if (!saved)
            return std::unexpected{saved.error()};
        if (saved->snapshot_.options_ != *options || saved->snapshot_.revision_ != next)
            return failure(ErrorCode::StorageFailure, "queue.write");
        if (auto active = check_queue_write(deadline, cancellation); !active)
            return std::unexpected{active.error()};
        return std::move(saved->snapshot_);
    });
}

namespace
{
Result<LocalQueueSelection> favorite_route(sqlite3* db, domain::TrackId track, const domain::ProviderId& owner)
{
    auto rows = read_favorite_route(db, track.value().to_string(), owner.value());
    if (!rows)
        return sqlite_failure(rows.error(), "library.read");
    if (rows->empty())
        return failure(ErrorCode::NotFound, "library.favoriteSourceMissing");
    auto& [source, asset] = rows->front();
    const auto id         = domain::Uuid::parse(source);
    if (!id || id->to_string() != source)
        return failure(ErrorCode::StorageFailure, "library.sourceId");
    return LocalQueueSelection{domain::SourceId{*id}, owner, std::move(asset)};
}
} /* namespace */

Result<LocalQueueSelection> DatabaseService::local_favorite_source(domain::TrackId           track,
                                                                   const domain::ProviderId& owner) const
{
    return transact(impl_->db_, TransactionMode::Read, [&](sqlite3* db) { return favorite_route(db, track, owner); });
}

Result<LocalQueueSnapshot> DatabaseService::reselect_local_favorite(domain::TrackId track, domain::LocalAssetId asset,
                                                                    const domain::ProviderId&       owner,
                                                                    domain::AggregateRevision       expectedRevision,
                                                                    const domain::OperationContext& request)
{
    return transact(impl_->db_, TransactionMode::Write, [&](sqlite3* db) -> Result<LocalQueueSnapshot> {
        if (auto active = request.check_active(domain::SteadyTimePoint::clock::now()); !active)
            return std::unexpected{active.error()};
        auto queue = read_local_queue(db);
        if (!queue)
            return std::unexpected{queue.error()};
        if (queue->snapshot_.revision_ != expectedRevision)
            return failure(ErrorCode::Conflict, "queue.conflict");
        const auto id = asset.value().to_string();
        /* en: Append a binding, never rewrite the source of an existing queue item or saved checkpoint.
         * zh_CN: 只追加来源，不改写已有队列项或检查点对应的来源。 */
        auto saved = write_queue_rows(
            db,
            "INSERT INTO "
            "track_sources(source_id,track_id,provider_id,stable_id,quality_json,match_json,capabilities_json,"
            "availability,revision,updated_at) "
            "SELECT ?1,f.track_id,a.provider_id,a.asset_id,'{}','{}','{}','available',0,?4 FROM favorites f JOIN "
            "local_assets a "
            "ON a.asset_id=?1 AND a.provider_id=?3 AND a.authorization_state='active' WHERE f.track_id=?2",
            id, track.value().to_string(), owner.value(), wall_time_ms());
        if (!saved)
            return std::unexpected{saved.error()};
        if (sqlite3_changes(db) != 1)
            return failure(ErrorCode::NotFound, "library.favoriteSourceMissing");
        if (auto active = request.check_active(domain::SteadyTimePoint::clock::now()); !active)
            return std::unexpected{active.error()};
        return std::move(queue->snapshot_);
    });
}

Result<LocalQueueSnapshot>
DatabaseService::insert_local_playback(const LocalQueueItem& item, domain::LocalAssetId asset, domain::SourceId source,
                                       const domain::ProviderId& owner, domain::AggregateRevision expectedRevision,
                                       domain::SteadyTimePoint deadline, domain::CancellationView cancellation,
                                       LocalQueueInsertMode mode)
{
    const bool favorite{mode == LocalQueueInsertMode::PlayFavorite || mode == LocalQueueInsertMode::AppendFavorite};
    if (!favorite && mode != LocalQueueInsertMode::PlayNow && mode != LocalQueueInsertMode::Next &&
        mode != LocalQueueInsertMode::Append)
        return failure(ErrorCode::InvalidArgument, "queue.invalidInsertMode");
    if (auto active{check_queue_write(deadline, cancellation)}; !active)
        return std::unexpected{std::move(active.error())};
    return transact(impl_->db_, TransactionMode::Write, [&](sqlite3* db) -> Result<LocalQueueSnapshot> {
        const auto previous{read_local_queue(db)};
        if (!previous)
            return std::unexpected{previous.error()};
        const auto& snapshot{previous->snapshot_};
        if (snapshot.revision_ != expectedRevision)
            return failure(ErrorCode::Conflict, "queue.conflict");
        if (expectedRevision >= std::numeric_limits<std::int64_t>::max())
            return failure(ErrorCode::StorageFailure, "queue.revisionOverflow");
        const auto next{expectedRevision + 1};
        if (auto active{check_queue_write(deadline, cancellation)}; !active)
            return std::unexpected{std::move(active.error())};
        const auto assetId{asset.value().to_string()};
        const auto grant{owned_local_asset(db, assetId, owner)};
        if (!grant)
            return std::unexpected{grant.error()};
        if (grant->authorization_state != "active")
            return failure(ErrorCode::Forbidden, "local_media.asset_not_active");
        const bool selectItem{mode == LocalQueueInsertMode::PlayNow || mode == LocalQueueInsertMode::PlayFavorite};
        auto       index{static_cast<std::int64_t>(snapshot.items_.size())};
        if (mode != LocalQueueInsertMode::Append && mode != LocalQueueInsertMode::AppendFavorite && snapshot.current_)
            index = std::ranges::find(snapshot.items_, *snapshot.current_, &LocalQueueItem::id_) -
                    snapshot.items_.begin() + 1;
        const auto now{
            std::chrono::floor<std::chrono::milliseconds>(std::chrono::system_clock::now()).time_since_epoch().count()};
        const auto itemId{item.id_.value().to_string()};
        const auto trackId{item.track_.value().to_string()};
        const auto sourceId{source.value().to_string()};
        /* en: Only selecting a new current item invalidates its predecessor's checkpoint.
         * zh_CN: 只有选中新当前项时才清除旧项的检查点。 */
        if (selectItem)
            if (auto cleared{edit_local_queue(db, "DELETE FROM queue_resume_checkpoint WHERE queue_id=?1")}; !cleared)
                return std::unexpected{std::move(cleared.error())};
        if (auto state{edit_local_queue(
                db,
                "INSERT INTO "
                "queue_state(queue_id,revision,current_item_id,repeat_mode,shuffle,volume,muted,updated_at) "
                "VALUES(?1,?2,NULL,'off',0,1.0,0,?3) ON CONFLICT(queue_id) DO UPDATE SET "
                "current_item_id=CASE WHEN ?4 THEN NULL ELSE queue_state.current_item_id END,"
                "revision=excluded.revision,updated_at=excluded.updated_at",
                next, now, static_cast<int>(selectItem))};
            !state)
            return std::unexpected{std::move(state.error())};
        if (sqlite3_changes(db) != 1)
            return failure(ErrorCode::InvalidState, "queue.protectedState");
        if (auto moved{edit_local_queue(
                db, "UPDATE queue_items SET position=-position-1 WHERE queue_id=?1 AND position>=?2", index)};
            !moved)
            return std::unexpected{std::move(moved.error())};
        if (auto moved{
                edit_local_queue(db, "UPDATE queue_items SET position=-position WHERE queue_id=?1 AND position<0")};
            !moved)
            return std::unexpected{std::move(moved.error())};
        if (favorite)
        {
            auto latest = favorite_route(db, item.track_, owner);
            if (!latest)
                return std::unexpected{latest.error()};
            if (latest->source_ != source || latest->stableId_ != assetId)
                return failure(ErrorCode::Conflict, "library.favoriteSourceChanged");
        }
        else
        {
            if (auto written{write_queue_rows(
                    db,
                    "INSERT INTO tracks(track_id,title,version_json,created_at,updated_at) VALUES(?1,?2,'{}',?3,?3)",
                    trackId, grant->display_name, now)};
                !written)
                return std::unexpected{std::move(written.error())};
            if (auto written{write_queue_rows(
                    db,
                    "INSERT INTO track_sources(source_id,track_id,provider_id,stable_id,quality_json,match_json,"
                    "capabilities_json,availability,revision,updated_at) "
                    "VALUES(?1,?2,?3,?4,'{}','{}','{}','available',0,?5)",
                    sourceId, trackId, owner.value(), assetId, now)};
                !written)
                return std::unexpected{std::move(written.error())};
        }
        if (auto written{edit_local_queue(
                db,
                "INSERT INTO queue_items(queue_id,item_id,track_id,selected_source_id,origin,position,added_at) "
                "VALUES(?1,?2,?3,?4,'local',?5,?6)",
                itemId, trackId, sourceId, index, now)};
            !written)
            return std::unexpected{std::move(written.error())};
        if (snapshot.options_.shuffle_)
        {
            auto order = shuffle_order(snapshot);
            auto at    = order.end();
            if (snapshot.current_)
            {
                at = std::next(std::ranges::find(order, *snapshot.current_));
                if (mode == LocalQueueInsertMode::Append || mode == LocalQueueInsertMode::AppendFavorite)
                {
                    std::mt19937 random{std::random_device{}()};
                    at += std::uniform_int_distribution<std::ptrdiff_t>{0, order.end() - at}(random);
                }
            }
            order.insert(at, item.id_);
            if (auto stored = store_shuffle_order(db, order); !stored)
                return std::unexpected{stored.error()};
        }
        if (selectItem)
            if (auto selected{
                    edit_local_queue(db, "UPDATE queue_state SET current_item_id=?2 WHERE queue_id=?1", itemId)};
                !selected)
                return std::unexpected{std::move(selected.error())};
        auto saved{read_local_queue(db)};
        if (!saved)
            return std::unexpected{saved.error()};
        auto items{snapshot.items_};
        items.insert(items.begin() + index, item);
        const auto& result{saved->snapshot_};
        if (result.revision_ != next || result.current_ != (selectItem ? std::optional{item.id_} : snapshot.current_) ||
            result.items_ != items || (selectItem && result.checkpoint_))
            return failure(ErrorCode::StorageFailure, "queue.write");
        const auto& inserted{result.items_[static_cast<std::size_t>(index)].selection_};
        if (result.items_[static_cast<std::size_t>(index)].unavailable_ || !inserted || inserted->source_ != source ||
            inserted->provider_ != owner || inserted->stableId_ != assetId)
            return failure(ErrorCode::StorageFailure, "queue.write");
        if (auto active{check_queue_write(deadline, cancellation)}; !active)
            return std::unexpected{std::move(active.error())};
        return std::move(saved->snapshot_);
    });
}

Result<LocalQueueSnapshot> DatabaseService::edit_local_queue_selection(std::optional<domain::QueueItemId> current,
                                                                       std::optional<domain::QueueItemId> removed,
                                                                       domain::AggregateRevision expectedRevision,
                                                                       domain::SteadyTimePoint   deadline,
                                                                       domain::CancellationView  cancellation)
{
    if (auto active{check_queue_write(deadline, cancellation)}; !active)
        return std::unexpected{std::move(active.error())};
    return transact(impl_->db_, TransactionMode::Write, [&](sqlite3* db) -> Result<LocalQueueSnapshot> {
        auto previous{read_local_queue(db)};
        if (!previous)
            return std::unexpected{std::move(previous.error())};
        auto& snapshot{previous->snapshot_};
        if (snapshot.revision_ != expectedRevision)
            return failure(ErrorCode::Conflict, "queue.conflict");
        const auto removedRow{std::ranges::find(snapshot.items_, removed, &LocalQueueItem::id_)};
        if ((removed && removedRow == snapshot.items_.end()) ||
            (current && (current == removed ||
                         std::ranges::find(snapshot.items_, *current, &LocalQueueItem::id_) == snapshot.items_.end())))
            return failure(ErrorCode::InvalidArgument, "queue.itemNotFound");
        if (snapshot.current_ == current && !removed)
            return std::move(snapshot);
        if (expectedRevision >= std::numeric_limits<std::int64_t>::max())
            return failure(ErrorCode::StorageFailure, "queue.revisionOverflow");
        if (auto active{check_queue_write(deadline, cancellation)}; !active)
            return std::unexpected{std::move(active.error())};
        if (snapshot.current_ != current)
            if (auto cleared{edit_local_queue(db, "DELETE FROM queue_resume_checkpoint WHERE queue_id=?1")}; !cleared)
                return std::unexpected{std::move(cleared.error())};
        const auto next{expectedRevision + 1};
        const auto updated{
            edit_local_queue(db,
                             "UPDATE queue_state SET current_item_id=NULLIF(?2,''),revision=?3,updated_at=?4 "
                             "WHERE queue_id=?1",
                             current ? current->value().to_string() : std::string{}, next, wall_time_ms())};
        if (!updated)
            return std::unexpected{std::move(updated.error())};
        if (sqlite3_changes(db) != 1)
            return failure(ErrorCode::InvalidState, "queue.protectedState");
        if (removed)
        {
            const auto index{removedRow - snapshot.items_.begin()};
            if (auto deleted{edit_local_queue(db, "DELETE FROM queue_items WHERE queue_id=?1 AND item_id=?2",
                                              removed->value().to_string())};
                !deleted)
                return std::unexpected{std::move(deleted.error())};
            /* en: Two passes avoid collisions with the old positive positions during compaction.
             * zh_CN: 分两次更新，避免压紧位置时与旧的正值冲突。 */
            if (auto shifted{edit_local_queue(
                    db, "UPDATE queue_items SET position=-position WHERE queue_id=?1 AND position>?2", index)};
                !shifted)
                return std::unexpected{std::move(shifted.error())};
            if (auto packed{edit_local_queue(
                    db, "UPDATE queue_items SET position=-position-1 WHERE queue_id=?1 AND position<0")};
                !packed)
                return std::unexpected{std::move(packed.error())};
            snapshot.items_.erase(removedRow);
        }
        auto saved{read_local_queue(db)};
        if (!saved)
            return std::unexpected{std::move(saved.error())};
        if (saved->snapshot_.revision_ != next || saved->snapshot_.current_ != current ||
            saved->snapshot_.items_ != snapshot.items_)
            return failure(ErrorCode::StorageFailure, "queue.write");
        if (auto active{check_queue_write(deadline, cancellation)}; !active)
            return std::unexpected{std::move(active.error())};
        return std::move(saved->snapshot_);
    });
}

Result<void> DatabaseService::save_local_queue_checkpoint(const LocalQueueItem&                      item,
                                                          domain::AggregateRevision                  expectedRevision,
                                                          const std::optional<LocalQueueCheckpoint>& checkpoint,
                                                          domain::SteadyTimePoint                    deadline,
                                                          domain::CancellationView                   cancellation)
{
    const auto active{[&]() -> Result<void> {
        if (cancellation.is_cancelled())
            return failure(ErrorCode::Cancelled, "queue.checkpointCancelled");
        if (domain::SteadyTimePoint::clock::now() >= deadline)
            return failure(ErrorCode::DeadlineExceeded, "queue.checkpointDeadline");
        return {};
    }};
    if (auto status{active()}; !status)
        return status;
    if (checkpoint)
    {
        const auto& edition{checkpoint->edition_};
        const auto  position{checkpoint->positionMs_};
        const bool  full{edition.extent_ == domain::MediaExtent::FullTrack && !edition.previewEndMs_};
        const bool  preview{edition.extent_ == domain::MediaExtent::Preview && edition.previewEndMs_ >= position};
        if (!edition.version_ || !position || !(full || preview))
            return failure(ErrorCode::InvalidArgument, "queue.invalidCheckpoint");
    }
    return transact(impl_->db_, TransactionMode::Write, [&](sqlite3* db) -> Result<void> {
        if (auto status{active()}; !status)
            return status;
        const auto previous{read_local_queue(db)};
        if (!previous)
            return std::unexpected{previous.error()};
        const auto& snapshot{previous->snapshot_};
        /* en: Check the item and revision under the write lock, including when clearing an old position.
         * zh_CN: 持写锁校验当前项和修订号，清除旧位置也不例外。 */
        if (snapshot.revision_ != expectedRevision || snapshot.current_ != item.id_ ||
            std::ranges::find(snapshot.items_, item) == snapshot.items_.end())
            return failure(ErrorCode::Conflict, "queue.conflict");
        if (checkpoint)
        {
            const auto& [source, edition, position]{*checkpoint};
            const auto written{edit_local_queue(
                db,
                "INSERT INTO queue_resume_checkpoint(queue_id,item_id,track_id,source_id,variant_id,media_version_id,"
                "extent,preview_end_ms,position_ms) "
                "SELECT ?1,?2,?3,source_id,NULLIF(?5,''),?6,?7,NULLIF(?8,0),?9 FROM track_sources "
                "WHERE source_id=?4 AND track_id=?3 ON CONFLICT(queue_id) DO UPDATE SET "
                "item_id=excluded.item_id,track_id=excluded.track_id,source_id=excluded.source_id,"
                "variant_id=excluded.variant_id,media_version_id=excluded.media_version_id,extent=excluded.extent,"
                "preview_end_ms=excluded.preview_end_ms,position_ms=excluded.position_ms",
                item.id_.value().to_string(), item.track_.value().to_string(), source.value().to_string(),
                edition.variant_ ? edition.variant_->value().to_string() : std::string{},
                edition.version_->value().to_string(),
                std::string{edition.extent_ == domain::MediaExtent::FullTrack ? "full" : "preview"},
                edition.previewEndMs_.value_or(0), position)};
            if (!written)
                return written;
            if (sqlite3_changes(db) != 1)
                return failure(ErrorCode::Conflict, "queue.checkpointSourceChanged");
        }
        else if (auto cleared{edit_local_queue(db, "DELETE FROM queue_resume_checkpoint WHERE queue_id=?1")}; !cleared)
            return cleared;
        return active();
    });
}

Result<domain::AggregateRevision> DatabaseService::replace_local_queue(std::span<const LocalQueueItem>    items,
                                                                       std::optional<domain::QueueItemId> current,
                                                                       domain::AggregateRevision expectedRevision)
{
    std::set<std::string> ids;
    for (const auto& item : items)
    {
        /* en: Name the pair to avoid clang-tidy 23.1.5 crashing when it analyzes a member of the temporary.
         * zh_CN: 为返回的 pair 命名，避免 clang-tidy 23.1.5 分析临时对象的成员时崩溃。 */
        const auto insertion{ids.insert(item.id_.value().to_string())};
        if (!insertion.second)
            return failure(ErrorCode::InvalidArgument, "queue.duplicateItem");
    }
    if (current && !ids.contains(current->value().to_string()))
        return failure(ErrorCode::InvalidArgument, "queue.currentNotInQueue");
    return transact(impl_->db_, TransactionMode::Write, [&](sqlite3* db) -> Result<domain::AggregateRevision> {
        const auto previous{read_local_queue(db)};
        if (!previous)
            return std::unexpected{previous.error()};
        if (previous->snapshot_.revision_ != expectedRevision)
            return failure(ErrorCode::Conflict, "queue.conflict");
        if (previous->protectedState_)
            return failure(ErrorCode::InvalidState, "queue.protectedState");
        if (expectedRevision == std::numeric_limits<std::int64_t>::max())
            return failure(ErrorCode::StorageFailure, "queue.revisionOverflow");
        const auto next{static_cast<std::int64_t>(expectedRevision + 1)};
        const auto now{
            std::chrono::floor<std::chrono::milliseconds>(std::chrono::system_clock::now()).time_since_epoch().count()};
        std::map<std::string, domain::TrackId> existing;
        for (const auto& item : previous->snapshot_.items_)
            existing.emplace(item.id_.value().to_string(), item.track_);
        const auto state{edit_local_queue(
            db,
            "INSERT INTO queue_state(queue_id,revision,current_item_id,repeat_mode,shuffle,volume,muted,updated_at) "
            "VALUES(?1,?2,NULL,'off',0,1.0,0,?3) ON CONFLICT(queue_id) DO UPDATE SET "
            "current_item_id=NULL,revision=excluded.revision,updated_at=excluded.updated_at",
            next, now)};
        if (!state)
            return std::unexpected{state.error()};
        /* en: Move old positions aside to satisfy SQLite's row-by-row uniqueness check. Retained item IDs
         * keep their original source and metadata; only the order changes.
         * zh_CN: 将原位置移到负数以满足 SQLite 逐行唯一性检查。保留项只改变顺序，来源和元数据不变。 */
        if (auto moved{edit_local_queue(db, "UPDATE queue_items SET position=-position-1 WHERE queue_id=?1")}; !moved)
            return std::unexpected{std::move(moved.error())};
        std::int64_t position{};
        for (const auto& item : items)
        {
            const auto id{item.id_.value().to_string()};
            const auto old{existing.find(id)};
            if (old != existing.end() && old->second != item.track_)
                return failure(ErrorCode::InvalidArgument, "queue.itemTrackChanged");
            const auto written{
                old != existing.end()
                    ? edit_local_queue(db, "UPDATE queue_items SET position=?3 WHERE queue_id=?1 AND item_id=?2", id,
                                       position)
                    : edit_local_queue(db,
                                       "INSERT INTO queue_items(queue_id,item_id,track_id,origin,position,added_at) "
                                       "VALUES(?1,?2,?3,'local',?4,?5)",
                                       id, item.track_.value().to_string(), position, now)};
            if (!written)
                return std::unexpected{written.error()};
            ++position;
        }
        if (auto removed{edit_local_queue(db, "DELETE FROM queue_items WHERE queue_id=?1 AND position<0")}; !removed)
            return std::unexpected{std::move(removed.error())};
        if (current)
        {
            if (auto selected{edit_local_queue(db, "UPDATE queue_state SET current_item_id=?2 WHERE queue_id=?1",
                                               current->value().to_string())};
                !selected)
                return std::unexpected{std::move(selected.error())};
        }
        const auto saved{read_local_queue(db)};
        if (!saved)
            return std::unexpected{saved.error()};
        if (const auto& snapshot{saved->snapshot_}; !std::cmp_equal(snapshot.revision_, next) ||
                                                    snapshot.current_ != current ||
                                                    !std::ranges::equal(snapshot.items_, items))
            return failure(ErrorCode::StorageFailure, "queue.write");
        return static_cast<domain::AggregateRevision>(next);
    });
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

namespace
{
constexpr std::string_view kLyricsIdentityPrefix{"{\"lrc\":["};
constexpr std::string_view kLyricsIdentitySuffix{"]}"};

std::string encode_media_identity(const std::optional<LocalLyricsIdentity>& lyrics)
{
    if (!lyrics)
        return "{}";
    return std::format("{}{},{},{},{}{}", kLyricsIdentityPrefix, lyrics->device_, lyrics->inode_, lyrics->size_,
                       lyrics->modifiedNs_, kLyricsIdentitySuffix);
}

std::optional<LocalLyricsIdentity> decode_media_identity(std::string_view json)
{
    if (!json.starts_with(kLyricsIdentityPrefix) || !json.ends_with(kLyricsIdentitySuffix) ||
        json.size() < kLyricsIdentityPrefix.size() + kLyricsIdentitySuffix.size())
        return std::nullopt;
    json.remove_prefix(kLyricsIdentityPrefix.size());
    json.remove_suffix(kLyricsIdentitySuffix.size());
    const auto          consume{[&](auto& field, bool last = false) {
        if (json.empty())
            return false;
        const auto* end{json.data() + json.size()};
        const auto  parsed{std::from_chars(json.data(), end, field)};
        if (parsed.ec != std::errc{} || (last ? parsed.ptr != end : parsed.ptr == end || *parsed.ptr != ','))
            return false;
        json.remove_prefix(static_cast<std::size_t>(parsed.ptr - json.data()) + (last ? 0U : 1U));
        return true;
    }};
    LocalLyricsIdentity lyrics;
    if (!consume(lyrics.device_) || !consume(lyrics.inode_) || !consume(lyrics.size_) ||
        !consume(lyrics.modifiedNs_, true))
        return std::nullopt;
    return lyrics;
}
} /* namespace */

Result<void> DatabaseService::prepare_lyrics_rollback()
{
    return transact(impl_->db_, TransactionMode::Write, [](sqlite3* db) -> Result<void> {
        /* en: Restore only the format this feature writes; never change primary audio identity or authorization.
           zh_CN: 仅还原本功能写入的格式，不改变主音频身份或授权。 */
        return write_rows(db, "lyrics.prepareRollback", "lyrics.bindRollback",
                          "UPDATE local_assets SET media_identity_json='{}' "
                          "WHERE substr(media_identity_json,1,length(?1))=?1",
                          kLyricsIdentityPrefix);
    });
}

Result<void> DatabaseService::stage_local_asset(domain::LocalAssetId asset, const domain::ProviderId& owner,
                                                const LocalAssetSelection& selection)
{
    if (owner.value().empty() || !selection.path_.is_absolute() || selection.path_.native().contains('\0') ||
        selection.deviceId_.empty() || selection.inode_.empty() ||
        std::cmp_greater(selection.size_, std::numeric_limits<std::int64_t>::max()))
        return failure(ErrorCode::InvalidArgument, "local_media.asset_selection_invalid");
    const auto id{asset.value().to_string()};
    return transact(impl_->db_, TransactionMode::Write, [&](sqlite3* db) -> Result<void> {
        const auto existing{read_local_asset_row(db, id)};
        if (!existing)
            return sqlite_failure(existing.error(), "local_media.asset_read_failed");
        if (*existing)
            return failure(ErrorCode::Conflict, "local_media.asset_exists");
        const auto now{
            std::chrono::floor<std::chrono::milliseconds>(std::chrono::system_clock::now()).time_since_epoch().count()};
        return write_local_asset(
            db,
            "INSERT INTO local_assets(asset_id,provider_id,display_name,path_hint,device_id,inode,file_size,"
            "modified_ns,media_identity_json,authorization_state,created_at,updated_at) "
            "VALUES(?1,?2,?3,?4,?5,?6,?7,?8,?9,'staged',?10,?10)",
            id, owner.value(), selection.displayName_, selection.path_.native(), selection.deviceId_, selection.inode_,
            static_cast<std::int64_t>(selection.size_), selection.modifiedNs_, encode_media_identity(selection.lyrics_),
            now);
    });
}

Result<LocalAssetSelection> DatabaseService::load_active_local_asset(domain::LocalAssetId      asset,
                                                                     const domain::ProviderId& owner) const
{
    return transact(impl_->db_, TransactionMode::Read, [&](sqlite3* db) -> Result<LocalAssetSelection> {
        auto row{owned_local_asset(db, asset.value().to_string(), owner)};
        if (!row)
            return std::unexpected{std::move(row.error())};
        if (row->authorization_state != "active")
            return failure(ErrorCode::Forbidden, "local_media.asset_not_active");
        const std::filesystem::path path{row->path_hint};
        if (!path.is_absolute() || row->path_hint.contains('\0') || !row->device_id || row->device_id->empty() ||
            !row->inode || row->inode->empty() || !row->file_size || *row->file_size < 0 || !row->modified_ns ||
            row->content_fingerprint)
            return failure(ErrorCode::StorageFailure, "local_media.asset_identity_invalid");
        /* en: An unrecognized optional lyric identity must neither grant sibling access nor invalidate audio.
           zh_CN: 无法识别的可选歌词身份既不授予相邻文件访问，也不使音频授权失效。 */
        return LocalAssetSelection{path,
                                   std::move(row->display_name),
                                   std::move(*row->device_id),
                                   std::move(*row->inode),
                                   static_cast<std::uint64_t>(*row->file_size),
                                   *row->modified_ns,
                                   decode_media_identity(row->media_identity_json)};
    });
}

Result<bool> DatabaseService::local_asset_revoked(domain::LocalAssetId asset, const domain::ProviderId& owner) const
{
    return transact(impl_->db_, TransactionMode::Read, [&](sqlite3* db) {
        return owned_local_asset(db, asset.value().to_string(), owner).transform(is_revoked);
    });
}

Result<void> DatabaseService::change_local_asset(domain::LocalAssetId asset, const domain::ProviderId& owner,
                                                 LocalAssetChange change)
{
    const auto id{asset.value().to_string()};
    const auto mode{change == LocalAssetChange::Activate ? TransactionMode::ActivateAuthorization
                                                         : TransactionMode::Write};
    return transact(impl_->db_, mode, [&](sqlite3* db) -> Result<void> {
        const auto row{owned_local_asset(db, id, owner)};
        if (!row)
        {
            if (change == LocalAssetChange::DiscardStaged && row.error().code_ == ErrorCode::NotFound)
                return {};
            return std::unexpected{row.error()};
        }
        const bool staged{row->authorization_state == "staged"};
        const auto now{
            std::chrono::floor<std::chrono::milliseconds>(std::chrono::system_clock::now()).time_since_epoch().count()};
        switch (change)
        {
        case LocalAssetChange::Activate:
            if (!staged)
                return failure(ErrorCode::InvalidState, "local_media.asset_not_staged");
            return write_local_asset(db,
                                     "UPDATE local_assets SET authorization_state='active',updated_at=?2 "
                                     "WHERE asset_id=?1",
                                     id, now);
        case LocalAssetChange::DiscardStaged:
            return staged ? write_local_asset(db, "DELETE FROM local_assets WHERE asset_id=?1", id) : Result<void>{};
        case LocalAssetChange::Revoke:
            if (is_revoked(*row))
                return {};
            return write_local_asset(db,
                                     "UPDATE local_assets SET authorization_state='revoked_pending',updated_at=?2 "
                                     "WHERE asset_id=?1",
                                     id, now);
        case LocalAssetChange::FinishRevocation:
            if (!is_revoked(*row))
                return failure(ErrorCode::InvalidState, "local_media.asset_not_revoked");
            if (row->authorization_state == "revoked")
                return {};
            return write_local_asset(
                db,
                "UPDATE local_assets SET authorization_state='revoked',path_hint='',"
                "display_name='',device_id=NULL,inode=NULL,file_size=NULL,modified_ns=NULL,"
                "content_fingerprint=NULL,media_identity_json='{}',updated_at=?2 WHERE asset_id=?1",
                id, now);
        }
        return failure(ErrorCode::InvalidArgument, "local_media.asset_change_invalid");
    });
}

} /* namespace tone_ferry::core::data */
