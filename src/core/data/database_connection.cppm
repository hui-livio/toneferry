module;

#include <cerrno>
#include <fcntl.h>
#include <linux/fs.h>
#include <sqlite3.h>
#include <stdlib.h>
#include <sys/stat.h>
#include <sys/syscall.h>
#include <unistd.h>

module ToneFerry.Core.Data:Connection;

import std;
import ToneFerry.Core.Domain;
import :Api;

namespace tone_ferry::core::data
{
namespace database_detail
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

} /* namespace database_detail */

struct DatabaseService::Impl
{
    database_detail::Database db_;
    std::filesystem::path     path_;
};

} /* namespace tone_ferry::core::data */
