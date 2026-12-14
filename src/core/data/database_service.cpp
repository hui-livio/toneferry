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
import ToneFerry.Core.Domain;
import :Connection;
import :Repository;
import :InitialMigration;

namespace tone_ferry::core::data
{
using namespace database_detail;

namespace database_detail
{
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

} /* namespace database_detail */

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

} /* namespace tone_ferry::core::data */
