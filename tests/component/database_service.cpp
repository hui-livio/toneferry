#include <catch2/catch_test_macros.hpp>
#include <catch2/generators/catch_generators.hpp>
#include <cerrno>
#include <sqlite3.h>
#include <stdlib.h>
#include <sys/wait.h>
#include <unistd.h>

import std;
import ToneFerry.Core.Application;
import ToneFerry.Test.PlayerClockSample;
import ToneFerry.Test.VirtualClock;
import ToneFerry.Core.Data;
import ToneFerry.Core.Domain;
import ToneFerry.Platform.Arch.InstanceLock;
import ToneFerry.Platform.Arch.LocalFileHost;

namespace
{
namespace data   = tone_ferry::core::data;
namespace domain = tone_ferry::core::domain;
namespace fs     = std::filesystem;

class DatabaseDirectory
{
public:
    DatabaseDirectory()
    {
        auto        pattern{(fs::temp_directory_path() / "toneferry-database-XXXXXX").string()};
        const auto* directory{::mkdtemp(pattern.data())};
        REQUIRE(directory != nullptr);
        root_ = directory;
    }

    ~DatabaseDirectory()
    {
        std::error_code error;
        fs::remove_all(root_, error);
    }

    DatabaseDirectory(const DatabaseDirectory&)            = delete;
    DatabaseDirectory& operator=(const DatabaseDirectory&) = delete;

    const fs::path& root() const
    {
        return root_;
    }

    fs::path data_directory() const
    {
        return root_ / "toneferry";
    }

    fs::path database_path() const
    {
        return data_directory() / "toneferry.db";
    }

private:
    fs::path root_;
};

class Probe
{
public:
    explicit Probe(const fs::path& path)
    {
        sqlite3*   raw{};
        const auto code{sqlite3_open_v2(path.c_str(), &raw, SQLITE_OPEN_READWRITE | SQLITE_OPEN_CREATE, nullptr)};
        db_.reset(raw);
        REQUIRE(code == SQLITE_OK);
    }

    void execute(const char* sql)
    {
        REQUIRE(sqlite3_exec(db_.get(), sql, nullptr, nullptr, nullptr) == SQLITE_OK);
    }

    std::string scalar(const char* sql)
    {
        sqlite3_stmt* raw{};
        const auto    code{sqlite3_prepare_v2(db_.get(), sql, -1, &raw, nullptr)};
        const std::unique_ptr<sqlite3_stmt, decltype(&sqlite3_finalize)> statement{raw, sqlite3_finalize};
        REQUIRE(code == SQLITE_OK);
        REQUIRE(sqlite3_step(statement.get()) == SQLITE_ROW);
        const auto* text{sqlite3_column_text(statement.get(), 0)};
        REQUIRE(text != nullptr);
        const std::string value{reinterpret_cast<const char*>(text)};
        REQUIRE(sqlite3_step(statement.get()) == SQLITE_DONE);
        return value;
    }

    sqlite3* handle() const noexcept
    {
        return db_.get();
    }

private:
    std::unique_ptr<sqlite3, decltype(&sqlite3_close)> db_{nullptr, sqlite3_close};
};

int deny_migration_record(void*, int action, const char* table, const char*, const char*, const char*) noexcept
{
    return action == SQLITE_INSERT && std::string_view{table} == "schema_migrations" ? SQLITE_DENY : SQLITE_OK;
}

int deny_migration_on_open(sqlite3* db, char**, const sqlite3_api_routines*) noexcept
{
    return sqlite3_set_authorizer(db, deny_migration_record, nullptr);
}

class SqliteAutoExtension
{
public:
    explicit SqliteAutoExtension(int (*entry)(sqlite3*, char**, const sqlite3_api_routines*))
        : entry_{reinterpret_cast<void (*)()>(entry)}
    {
        REQUIRE(sqlite3_auto_extension(entry_) == SQLITE_OK);
    }

    ~SqliteAutoExtension()
    {
        sqlite3_cancel_auto_extension(entry_);
    }

    SqliteAutoExtension(const SqliteAutoExtension&)            = delete;
    SqliteAutoExtension& operator=(const SqliteAutoExtension&) = delete;

private:
    void (*entry_)();
};

sqlite3* openedFileConnection{};

int capture_file_connection(sqlite3* db, char**, const sqlite3_api_routines*) noexcept
{
    if (const auto* filename{sqlite3_db_filename(db, "main")}; filename && *filename)
        openedFileConnection = db;
    return SQLITE_OK;
}

int run_database_maintenance(const fs::path& xdgDataHome, std::vector<std::string> arguments)
{
    const auto child{::fork()};
    if (child < 0)
    {
        return -1;
    }
    if (child == 0)
    {
        if (::setenv("XDG_DATA_HOME", xdgDataHome.c_str(), 1) != 0)
        {
            ::_exit(127);
        }
        arguments.insert(arguments.begin(), "toneferry-db");
        std::vector<char*> argv;
        for (auto& argument : arguments)
        {
            argv.push_back(argument.data());
        }
        argv.push_back(nullptr);
        ::execv(TONE_FERRY_DATABASE_MAINTENANCE_BINARY, argv.data());
        ::_exit(127);
    }

    int status{};
    while (::waitpid(child, &status, 0) < 0)
    {
        if (errno != EINTR)
        {
            return -1;
        }
    }
    return WIFEXITED(status) ? WEXITSTATUS(status) : -1;
}
} /* namespace */

TEST_CASE("shutdown WAL checkpoint reports pinned frames and honors its deadline", "[database][checkpoint]")
{
    using namespace std::chrono_literals;
    using Clock = std::chrono::steady_clock;
    DatabaseDirectory files;
    auto              service{data::DatabaseService::open(files.data_directory())};
    REQUIRE(service);
    Probe reader{files.database_path()};
    reader.execute("BEGIN");
    REQUIRE(reader.scalar("SELECT count(*) FROM settings") == "0");
    REQUIRE((*service)->set_font_scale(175, 0));
    auto blocked{(*service)->checkpoint(Clock::now() + 1s)};
    REQUIRE_FALSE(blocked);
    CHECK(blocked.error().code_ == domain::ErrorCode::Busy);
    reader.execute("COMMIT");
    auto expired{(*service)->checkpoint(Clock::now() - 1ms)};
    REQUIRE_FALSE(expired);
    CHECK(expired.error().code_ == domain::ErrorCode::DeadlineExceeded);
    REQUIRE((*service)->checkpoint(Clock::now() + 1s));
    CHECK(reader.scalar("SELECT value_json FROM settings WHERE key='appearance.fontScale'") == "175");
}

TEST_CASE("DB-07 creates a consistent private backup from the live WAL", "[database][backup]")
{
    DatabaseDirectory files;
    auto              service{data::DatabaseService::open(files.data_directory())};
    REQUIRE(service);
    Probe reader{files.database_path()};
    reader.execute("BEGIN");
    REQUIRE(reader.scalar("SELECT count(*) FROM settings") == "0");
    REQUIRE((*service)->set_font_scale(175, 0));

    const auto backup{(*service)->create_backup()};

    REQUIRE(backup);
    CHECK(backup->parent_path() == files.data_directory() / "backups");
    CHECK(fs::status(backup->parent_path()).permissions() == fs::perms::owner_all);
    CHECK(fs::status(*backup).permissions() == (fs::perms::owner_read | fs::perms::owner_write));
    CHECK_FALSE(fs::exists(backup->string() + "-wal"));
    CHECK_FALSE(fs::exists(backup->string() + "-shm"));
    Probe snapshot{*backup};
    CHECK(snapshot.scalar("PRAGMA quick_check") == "ok");
    CHECK(snapshot.scalar("SELECT value_json FROM settings WHERE key='appearance.fontScale'") == "175");
    CHECK(reader.scalar("SELECT count(*) FROM settings") == "0");
    reader.execute("ROLLBACK");
}

TEST_CASE("DB-07 restores a verified backup to a new file and preserves existing files", "[database][backup]")
{
    DatabaseDirectory files;
    auto              service{data::DatabaseService::open(files.data_directory())};
    REQUIRE(service);
    REQUIRE((*service)->set_font_scale(150, 0));
    const auto backup{(*service)->create_backup()};
    REQUIRE(backup);
    const auto restored{files.root() / "restored.db"};

    REQUIRE(data::DatabaseService::restore_backup(*backup, restored));

    Probe recovered{restored};
    CHECK(recovered.scalar("PRAGMA quick_check") == "ok");
    CHECK(recovered.scalar("SELECT value_json FROM settings WHERE key='appearance.fontScale'") == "150");
    const auto occupied{files.root() / "occupied.db"};
    {
        std::ofstream marker{occupied};
        REQUIRE(marker);
        marker << "preserve";
    }
    const auto rejected{data::DatabaseService::restore_backup(*backup, occupied)};
    REQUIRE_FALSE(rejected);
    std::ifstream marker{occupied};
    std::string   content;
    marker >> content;
    CHECK(content == "preserve");
    const auto staleSidecar{files.root() / "sidecar.db-wal"};
    {
        std::ofstream sidecar{staleSidecar};
        REQUIRE(sidecar);
        sidecar << "preserve sidecar";
    }
    fs::permissions(staleSidecar, fs::perms::owner_read | fs::perms::owner_write);
    const auto sidecarRejected{data::DatabaseService::restore_backup(*backup, files.root() / "sidecar.db")};
    REQUIRE_FALSE(sidecarRejected);
    CHECK(sidecarRejected.error().code_ == domain::ErrorCode::Conflict);
    std::ifstream sidecar{staleSidecar};
    content.clear();
    std::getline(sidecar, content);
    CHECK(content == "preserve sidecar");
    CHECK((*service)->load_font_scale()->percent_ == 150);
}

TEST_CASE("DB-07 maintenance command respects the lock and restores while the database is corrupt",
          "[database][backup]")
{
    using tone_ferry::platform::arch::InstanceLock;
    DatabaseDirectory files;
    const auto        xdgDataHome{files.root() / "xdg"};
    const auto        directory{xdgDataHome / "toneferry"};
    {
        auto service{data::DatabaseService::open(directory)};
        REQUIRE(service);
        REQUIRE((*service)->set_font_scale(175, 0));
    }

    REQUIRE(run_database_maintenance(xdgDataHome, {"backup"}) == 0);
    const auto backups{directory / "backups"};
    REQUIRE(fs::exists(backups));
    const fs::directory_iterator backupEntry{backups};
    REQUIRE(backupEntry != fs::directory_iterator{});
    const auto backup{backupEntry->path()};
    {
        std::ofstream damaged{directory / "toneferry.db", std::ios::trunc};
        REQUIRE(damaged);
        damaged << "preserve damaged database";
    }
    const auto destination{directory / "toneferry.db.restore"};
    {
        auto lock{InstanceLock::acquire(directory)};
        REQUIRE(lock);
        CHECK(run_database_maintenance(xdgDataHome, {"restore", backup.string()}) != 0);
        CHECK_FALSE(fs::exists(destination));
    }

    REQUIRE(run_database_maintenance(xdgDataHome, {"restore", backup.string()}) == 0);

    std::ifstream damaged{directory / "toneferry.db"};
    std::string   content;
    std::getline(damaged, content);
    CHECK(content == "preserve damaged database");
    Probe recovered{destination};
    CHECK(recovered.scalar("PRAGMA quick_check") == "ok");
    CHECK(recovered.scalar("SELECT value_json FROM settings WHERE key='appearance.fontScale'") == "175");
}

TEST_CASE("DB-07 restores a backup after SQLite creates empty WAL sidecars", "[database][backup]")
{
    DatabaseDirectory files;
    auto              service{data::DatabaseService::open(files.data_directory())};
    REQUIRE(service);
    REQUIRE((*service)->set_font_scale(150, 0));
    const auto backup{(*service)->create_backup()};
    REQUIRE(backup);
    Probe reader{*backup};
    reader.execute("BEGIN");
    REQUIRE(reader.scalar("SELECT value_json FROM settings WHERE key='appearance.fontScale'") == "150");
    REQUIRE(fs::exists(backup->string() + "-wal"));
    REQUIRE(fs::file_size(backup->string() + "-wal") == 0);
    REQUIRE(fs::exists(backup->string() + "-shm"));
    const auto restored{files.root() / "restored.db"};

    REQUIRE(data::DatabaseService::restore_backup(*backup, restored));

    Probe recovered{restored};
    CHECK(recovered.scalar("SELECT value_json FROM settings WHERE key='appearance.fontScale'") == "150");
    CHECK(reader.scalar("SELECT value_json FROM settings WHERE key='appearance.fontScale'") == "150");
    reader.execute("ROLLBACK");
}

TEST_CASE("DB-07 rejects a corrupt backup without changing the source or destination", "[database][backup]")
{
    DatabaseDirectory files;
    auto              service{data::DatabaseService::open(files.data_directory())};
    REQUIRE(service);
    REQUIRE((*service)->set_font_scale(125, 0));
    const auto corrupt{files.root() / "corrupt.db"};
    {
        std::ofstream damaged{corrupt};
        REQUIRE(damaged);
        damaged << "not a database";
    }
    fs::permissions(corrupt, fs::perms::owner_read | fs::perms::owner_write);
    const auto restored{files.root() / "restored.db"};

    const auto rejected{data::DatabaseService::restore_backup(corrupt, restored)};

    REQUIRE_FALSE(rejected);
    CHECK(rejected.error().code_ == domain::ErrorCode::IntegrityFailure);
    CHECK_FALSE(fs::exists(restored));
    Probe original{files.database_path()};
    CHECK(original.scalar("SELECT value_json FROM settings WHERE key='appearance.fontScale'") == "125");
    std::ifstream damaged{corrupt};
    std::string   content;
    std::getline(damaged, content);
    CHECK(content == "not a database");
}

TEST_CASE("DB-07 rejects a corrupt backup WAL without changing either file", "[database][backup]")
{
    DatabaseDirectory files;
    auto              service{data::DatabaseService::open(files.data_directory())};
    REQUIRE(service);
    REQUIRE((*service)->set_font_scale(125, 0));
    const auto backup{(*service)->create_backup()};
    REQUIRE(backup);
    const auto wal{fs::path{backup->string() + "-wal"}};
    {
        std::ofstream damaged{wal};
        REQUIRE(damaged);
        damaged << "damaged WAL contents";
    }
    fs::permissions(wal, fs::perms::owner_read | fs::perms::owner_write);
    const auto restored{files.root() / "restored.db"};

    const auto rejected{data::DatabaseService::restore_backup(*backup, restored)};

    REQUIRE_FALSE(rejected);
    CHECK(rejected.error().code_ == domain::ErrorCode::IntegrityFailure);
    CHECK_FALSE(fs::exists(restored));
    std::ifstream damaged{wal};
    std::string   content;
    std::getline(damaged, content);
    CHECK(content == "damaged WAL contents");
}

TEST_CASE("DB-01 applies the initial SQLite migration once", "[database]")
{
    const DatabaseDirectory files;
    std::string             history;
    {
        auto opened{data::DatabaseService::open(files.data_directory())};
        REQUIRE(opened);
        REQUIRE((*opened)->health());
        CHECK(fs::status(files.data_directory()).permissions() == fs::perms::owner_all);
        auto privateFile{fs::perms::owner_read | fs::perms::owner_write};
        CHECK(fs::status(files.database_path()).permissions() == privateFile);
        CHECK(fs::status(files.database_path().string() + "-wal").permissions() == privateFile);
        CHECK(fs::status(files.database_path().string() + "-shm").permissions() == privateFile);
        Probe db{files.database_path()};
        CHECK(db.scalar("PRAGMA journal_mode") == "wal");
        CHECK(db.scalar("SELECT count(*) FROM sqlite_schema WHERE type='table'") == "20");
        CHECK(db.scalar("SELECT version FROM schema_migrations") == "1");
        CHECK(db.scalar("SELECT name FROM schema_migrations") == "0001_initial.sql");
        CHECK(db.scalar("SELECT app_version FROM schema_migrations") == domain::project_version());
        CHECK(db.scalar("SELECT length(checksum) FROM schema_migrations") == "64");
        db.execute("UPDATE schema_migrations SET applied_at=42");
        db.execute("INSERT INTO settings VALUES ('appearance.theme','\"dark\"',1,0)");
        history = db.scalar("SELECT checksum || ':' || applied_at FROM schema_migrations");
    }
    auto reopened{data::DatabaseService::open(files.data_directory())};
    REQUIRE(reopened);
    Probe db{files.database_path()};
    CHECK(db.scalar("SELECT checksum || ':' || applied_at FROM schema_migrations") == history);
    CHECK(db.scalar("SELECT value_json FROM settings") == "\"dark\"");
}

TEST_CASE("DB-01 rolls back the initial schema when migration recording fails", "[database]")
{
    const DatabaseDirectory files;
    {
        const SqliteAutoExtension injection{deny_migration_on_open};
        const auto                opened{data::DatabaseService::open(files.data_directory())};
        REQUIRE_FALSE(opened);
        CHECK(opened.error().messageKey_ == "database.recordMigration");
    }
    {
        Probe db{files.database_path()};
        CHECK(db.scalar("SELECT count(*) FROM sqlite_schema") == "0");
    }
    REQUIRE(data::DatabaseService::open(files.data_directory()));
}

TEST_CASE("DB-01 rejects unknown or unhealthy databases", "[database]")
{
    const DatabaseDirectory files;
    const char*             change{};
    bool                    initialize{true};
    SECTION("existing database with no migration history")
    {
        initialize = false;
        change     = "CREATE TABLE existing(value); INSERT INTO existing VALUES (42)";
    }
    SECTION("empty schema with another application's header")
    {
        initialize = false;
        change     = "PRAGMA application_id=1234";
    }
    SECTION("unknown version")
    {
        change = "UPDATE schema_migrations SET version=2";
    }
    SECTION("changed checksum")
    {
        change = "UPDATE schema_migrations SET checksum='unknown'";
    }
    SECTION("missing index")
    {
        change = "DROP INDEX track_sources_public_uq";
    }
    SECTION("foreign key violation")
    {
        change = "PRAGMA foreign_keys=OFF; INSERT INTO track_artists VALUES ('missing',0,'artist',NULL)";
    }
    SECTION("CHECK constraint violation")
    {
        change = "PRAGMA ignore_check_constraints=ON; INSERT INTO queue_state "
                 "(queue_id,repeat_mode,shuffle,volume,muted,updated_at) VALUES ('q','off',0,2,0,0)";
    }
    if (initialize)
    {
        REQUIRE(data::DatabaseService::open(files.data_directory()));
    }
    else
    {
        REQUIRE(fs::create_directory(files.data_directory(), files.root()));
    }
    Probe db{files.database_path()};
    if (!initialize)
    {
        fs::permissions(files.database_path(), fs::perms::owner_read | fs::perms::owner_write);
    }
    db.execute(change);
    const auto opened{data::DatabaseService::open(files.data_directory())};
    REQUIRE_FALSE(opened);
    CHECK(opened.error().code_ == domain::ErrorCode::IntegrityFailure);
    if (!initialize)
    {
        if (std::string_view{change}.starts_with("CREATE TABLE"))
        {
            CHECK(db.scalar("SELECT value FROM existing") == "42");
        }
        else
        {
            CHECK(db.scalar("PRAGMA application_id") == "1234");
            CHECK(db.scalar("SELECT count(*) FROM sqlite_schema") == "0");
        }
        CHECK(db.scalar("PRAGMA journal_mode") == "delete");
    }
}

TEST_CASE("DB-01 preserves an orphaned WAL for recovery", "[database]")
{
    const DatabaseDirectory files;
    REQUIRE(fs::create_directory(files.data_directory(), files.root()));
    bool mainExists{};
    SECTION("missing main file")
    {
    }
    SECTION("truncated main file")
    {
        std::ofstream empty{files.database_path(), std::ios::binary};
        REQUIRE(empty.good());
        fs::permissions(files.database_path(), fs::perms::owner_read | fs::perms::owner_write);
        mainExists = true;
    }
    const auto wal{files.database_path().string() + "-wal"};
    {
        std::ofstream output{wal, std::ios::binary};
        output << "orphaned WAL";
        REQUIRE(output.good());
    }
    fs::permissions(wal, fs::perms::owner_read | fs::perms::owner_write);
    const auto opened{data::DatabaseService::open(files.data_directory())};
    REQUIRE_FALSE(opened);
    CHECK(opened.error().code_ == domain::ErrorCode::IntegrityFailure);
    CHECK(fs::exists(files.database_path()) == mainExists);
    if (mainExists)
    {
        CHECK(fs::file_size(files.database_path()) == 0);
    }
    std::ifstream input{wal, std::ios::binary};
    std::string   content;
    REQUIRE(std::getline(input, content));
    CHECK(content == "orphaned WAL");
}

TEST_CASE("DB-01 rejects database paths with unsafe ownership boundaries", "[database]")
{
    const DatabaseDirectory files;
    REQUIRE(data::DatabaseService::open(files.data_directory()));
    SECTION("data directory accessible to other users")
    {
        fs::permissions(files.data_directory(), fs::perms::group_read, fs::perm_options::add);
    }
    SECTION("database accessible to other users")
    {
        fs::permissions(files.database_path(), fs::perms::group_read, fs::perm_options::add);
    }
    SECTION("symbolic link at the database path")
    {
        auto renamed{files.data_directory() / "other.db"};
        fs::rename(files.database_path(), renamed);
        fs::create_symlink(renamed, files.database_path());
    }
    SECTION("symbolic link at a WAL sidecar")
    {
        fs::create_symlink(files.database_path(), files.database_path().string() + "-wal");
    }
    const auto opened{data::DatabaseService::open(files.data_directory())};
    REQUIRE_FALSE(opened);
    CHECK(opened.error().code_ == domain::ErrorCode::Forbidden);
}

TEST_CASE("Settings output device shares the aggregate revision and requires explicit reset", "[database][settings]")
{
    const DatabaseDirectory files;
    auto                    opened{data::DatabaseService::open(files.data_directory())};
    REQUIRE(opened);
    auto& service{**opened};
    Probe db{files.database_path()};
    REQUIRE(service.load_output_device().value().empty());
    REQUIRE(service.set_font_scale(150, 0));
    CHECK_FALSE(service.set_output_device("", "name", 1));
    CHECK_FALSE(service.set_output_device("sink", "  ", 1));
    CHECK_FALSE(service.set_output_device(std::string_view{"a\0b", 3}, "name", 1));
    const auto saved{service.set_output_device("a'\\b", "USB \"耳机\"", 1)};
    REQUIRE(saved);
    CHECK(saved->revision_ == 2);
    CHECK(saved->percent_ == 150);
    CHECK(db.scalar("SELECT json_extract(value_json,'$.displayName') FROM settings WHERE key='device.output'") ==
          "USB \"耳机\"");
    const auto stale{service.set_output_device({}, {}, 1)};
    REQUIRE_FALSE(stale);
    CHECK(stale.error().code_ == domain::ErrorCode::Conflict);
    CHECK_FALSE(service.set_font_scale(125, 1));
    auto reopened{data::DatabaseService::open(files.data_directory())};
    REQUIRE(reopened);
    CHECK((*reopened)->load_output_device().value() == "a'\\b");
    for (const auto* malformed :
         {R"({"mode":"followSystemDefault","mode":"fixed"})", R"({"mode":"followSystemDefault","deviceId":null})",
          R"({"mode":"fixed","deviceId":"a","displayName":7})",
          R"({"mode":"fixed","deviceId":"a\u0000b","displayName":"name"})", R"({"mode":"fixed"})", "bad"})
    {
        CAPTURE(malformed);
        db.execute(std::format("UPDATE settings SET value_json='{}' WHERE key='device.output'", malformed).c_str());
        CHECK_FALSE(service.load_output_device());
        CHECK_FALSE(service.set_output_device("sink", "name", 2));
    }
    REQUIRE(service.set_output_device({}, {}, 2));
    CHECK(service.load_output_device().value().empty());
    CHECK(service.load_font_scale().value().revision_ == 3);
}

TEST_CASE("Settings font scale uses the aggregate revision and preserves other keys", "[database][settings]")
{
    const DatabaseDirectory files;
    auto                    opened{data::DatabaseService::open(files.data_directory())};
    REQUIRE(opened);
    auto&      service{**opened};
    const auto initial{service.load_font_scale()};
    REQUIRE(initial);
    CHECK(initial->percent_ == 100);
    CHECK(initial->revision_ == 0);
    Probe db{files.database_path()};
    CHECK(db.scalar("SELECT count(*) FROM settings") == "0");
    db.execute("INSERT INTO settings VALUES ('future''s ? key','{\"x\":7}',4294967296,17)");
    const auto missing{service.load_font_scale()};
    REQUIRE(missing);
    CHECK(missing->percent_ == 100);
    REQUIRE(missing->revision_ == 4294967296LL);
    auto revision{missing->revision_};
    for (const int percent : {100, 125, 150, 175, 200})
    {
        const auto saved{service.set_font_scale(percent, revision)};
        REQUIRE(saved);
        CHECK(saved->percent_ == percent);
        CHECK(saved->revision_ == ++revision);
    }
    db.execute("UPDATE settings SET revision=5000000000 WHERE key!='appearance.fontScale'");
    const auto stale{service.set_font_scale(125, revision)};
    REQUIRE_FALSE(stale);
    CHECK(stale.error().code_ == domain::ErrorCode::Conflict);
    auto reopened{data::DatabaseService::open(files.data_directory())};
    REQUIRE(reopened);
    const auto current{(*reopened)->load_font_scale()};
    REQUIRE(current);
    CHECK(current->percent_ == 200);
    CHECK(current->revision_ == 5000000000LL);
    CHECK(db.scalar("SELECT value_json || ':' || updated_at FROM settings WHERE key!='appearance.fontScale'") ==
          "{\"x\":7}:17");
}

TEST_CASE("Settings rejects invalid changes and rolls back a failed commit", "[database][settings]")
{
    const DatabaseDirectory files;
    auto                    opened{data::DatabaseService::open(files.data_directory())};
    REQUIRE(opened);
    auto& service{**opened};
    Probe db{files.database_path()};
    for (const int percent : {75, 101, 225})
    {
        const auto invalid{service.set_font_scale(percent, 0)};
        REQUIRE_FALSE(invalid);
        CHECK(invalid.error().code_ == domain::ErrorCode::InvalidArgument);
    }
    db.execute("CREATE TABLE deferred_failure (parent TEXT REFERENCES settings(key) DEFERRABLE INITIALLY DEFERRED);"
               "CREATE TRIGGER fail_commit AFTER INSERT ON settings BEGIN "
               "INSERT INTO deferred_failure VALUES ('missing'); END");
    const auto failed{service.set_font_scale(125, 0)};
    REQUIRE_FALSE(failed);
    CHECK(failed.error().code_ == domain::ErrorCode::StorageFailure);
    CHECK(db.scalar("SELECT count(*) FROM settings") == "0");
    db.execute("DROP TRIGGER fail_commit");
    REQUIRE(service.set_font_scale(125, 0));
}

TEST_CASE("Settings rejects corrupt rows without overwriting them", "[database][settings]")
{
    const DatabaseDirectory files;
    auto                    opened{data::DatabaseService::open(files.data_directory())};
    REQUIRE(opened);
    auto& service{**opened};
    Probe db{files.database_path()};
    db.execute("INSERT INTO settings VALUES ('appearance.fontScale',char(9)||'125'||char(13),4,0)");
    const auto valid{service.load_font_scale()};
    REQUIRE(valid);
    CHECK(valid->percent_ == 125);
    SECTION("non-integer JSON")
    {
        db.execute("UPDATE settings SET value_json='125.0'");
    }
    SECTION("invalid JSON integer")
    {
        db.execute("UPDATE settings SET value_json='0125'");
    }
    SECTION("embedded NUL")
    {
        db.execute("UPDATE settings SET value_json='125'||char(0)||'0'");
    }
    SECTION("out of range")
    {
        db.execute("UPDATE settings SET value_json='225'");
    }
    SECTION("wrong step")
    {
        db.execute("UPDATE settings SET value_json='126'");
    }
    SECTION("BLOB with valid digits")
    {
        db.execute("UPDATE settings SET value_json=x'313235'");
    }
    SECTION("non-integer revision on another key")
    {
        db.execute("INSERT INTO settings VALUES ('other','true',4.5,0)");
    }
    SECTION("negative revision on another key")
    {
        db.execute("INSERT INTO settings VALUES ('other','true',-1,0)");
    }
    SECTION("failure after the first row")
    {
        db.execute("ALTER TABLE settings RENAME TO backing; CREATE VIEW settings AS SELECT * FROM backing UNION ALL "
                   "SELECT 'other', 'true', abs(-9223372036854775808), 0");
    }
    const auto loaded{service.load_font_scale()};
    REQUIRE_FALSE(loaded);
    CHECK(loaded.error().code_ == domain::ErrorCode::StorageFailure);
    const auto saved{service.set_font_scale(150, 4)};
    REQUIRE_FALSE(saved);
    CHECK(saved.error().code_ == domain::ErrorCode::StorageFailure);
    CHECK_FALSE(service.load_font_scale());
}

TEST_CASE("Settings rejects aggregate revision overflow", "[database][settings]")
{
    const DatabaseDirectory files;
    auto                    opened{data::DatabaseService::open(files.data_directory())};
    REQUIRE(opened);
    Probe db{files.database_path()};
    db.execute("INSERT INTO settings VALUES ('other','true',9223372036854775807,0)");
    const auto saved{(*opened)->set_font_scale(150, std::numeric_limits<std::int64_t>::max())};
    REQUIRE_FALSE(saved);
    CHECK(saved.error().code_ == domain::ErrorCode::StorageFailure);
    CHECK(db.scalar("SELECT count(*) FROM settings") == "1");
}

namespace
{
using Bytes   = std::vector<std::byte>;
using Changes = std::vector<data::PluginStorageChange>;

/* en: Independent installer fixture, never part of repository startup or storage authorization.
   zh_CN: 独立模拟安装完成的测试夹具，不参与仓储启动或存储授权。 */
void seed_installed_versions(Probe& db)
{
    db.execute(
        "PRAGMA foreign_keys=ON; BEGIN;"
        "INSERT INTO plugins(plugin_id,pinned_signer_public_key,active_version,previous_version,state,"
        "manifest_json,installed_at,updated_at) VALUES ('local',zeroblob(32),'v2','v1','enabled','{}',0,0),"
        "('other',zeroblob(32),'v2',NULL,'enabled','{}',0,0);"
        "INSERT INTO plugin_versions SELECT plugin_id,active_version,'fixture','digest','signer','fingerprint',"
        "'Trusted',NULL,'{}','healthy',0 FROM plugins;"
        "INSERT INTO plugin_versions SELECT plugin_id,previous_version,'fixture','digest','signer','fingerprint',"
        "'Trusted',NULL,'{}','healthy',0 FROM plugins WHERE previous_version IS NOT NULL; COMMIT");
}
} /* namespace */

TEST_CASE("S4-B6 first installation commits signer binding and version together", "[database][slots]")
{
    const DatabaseDirectory      files;
    const domain::PluginId       id{"toneferry.local-file"};
    const data::PluginActivation enabled{{42}, true};
    const data::PluginVersion    first{"1.0.0", "digest-a", "signer", "fingerprint", "{}"};
    const auto                   db{data::DatabaseService::open(files.data_directory())};
    REQUIRE(db);
    Probe      sql{files.database_path()};
    const auto install{[&] {
        return (*db)->switch_plugin_version(id, enabled.pinnedKey_, {}, first, data::PluginBinding::FirstInstall);
    }};
    sql.execute("CREATE TRIGGER reject_first BEFORE INSERT ON plugin_versions BEGIN SELECT RAISE(ABORT,'stop'); END");
    REQUIRE_FALSE(install());
    CHECK_FALSE((*db)->load_plugin_activation(id).value());
    CHECK(sql.scalar("SELECT count(*) FROM plugin_versions") == "0");
    sql.execute("DROP TRIGGER reject_first");
    REQUIRE(install());
    CHECK((*db)->load_plugin_activation(id).value() == enabled);
    CHECK((*db)->load_plugin_slots(id, enabled.pinnedKey_).value() == data::PluginSlots{first, std::nullopt});
    REQUIRE((*db)->set_plugin_activation(id, {enabled.pinnedKey_, false}));
    CHECK_FALSE(install());
    CHECK_FALSE((*db)->load_plugin_activation(id).value()->enabled_);
}

TEST_CASE("T12.3 imports the first package into an activation-only database", "[database][slots]")
{
    const DatabaseDirectory      files;
    const domain::PluginId       id{"toneferry.local-file"};
    const data::PluginActivation intent{{42}, GENERATE(true, false)};
    const auto&                  pin{intent.pinnedKey_};
    const data::PluginVersion    first{"1.0.0", "digest-a", "signer", "fingerprint", "{}"};
    {
        /* en: T12.2 used the same schema but wrote only the binding and intent. Seed that row
         * independently of today's activation writer to catch compatibility regressions.
         * zh_CN: T12.2 使用同一表结构，但只保存绑定和启停意图。独立于当前写入逻辑构造旧记录，检查兼容性。 */
        REQUIRE(data::DatabaseService::open(files.data_directory()));
        Probe db{files.database_path()};
        db.execute("INSERT INTO plugins(plugin_id,pinned_signer_public_key,state,manifest_json,installed_at,updated_at)"
                   " VALUES('toneferry.local-file',x'2a00000000000000000000000000000000000000000000000000000000000000',"
                   "'disabled','{}',1,1)");
        if (intent.enabled_)
            db.execute("UPDATE plugins SET state='enabled'");
    }
    {
        auto service{data::DatabaseService::open(files.data_directory())};
        REQUIRE(service);
        REQUIRE((*service)->load_plugin_activation(id).value() == intent);
        REQUIRE((*service)->load_plugin_slots(id, pin).value() == data::PluginSlots{});
        Probe db{files.database_path()};
        db.execute("CREATE TRIGGER reject_first BEFORE UPDATE ON plugins BEGIN SELECT RAISE(ABORT,'reject'); END");
        REQUIRE_FALSE((*service)->switch_plugin_version(id, pin, {}, first));
        CHECK(db.scalar("SELECT count(*) FROM plugin_versions") == "0");
        CHECK((*service)->load_plugin_activation(id).value() == intent);
        db.execute("DROP TRIGGER reject_first");
        REQUIRE((*service)->switch_plugin_version(id, pin, {}, first));
    }
    auto service{data::DatabaseService::open(files.data_directory())};
    REQUIRE(service);
    CHECK((*service)->load_plugin_activation(id).value() == intent);
    CHECK((*service)->load_plugin_slots(id, pin).value() == data::PluginSlots{first, std::nullopt});
    CHECK((*service)->get_plugin_storage({id, first.version_, 100, 10}, "key").has_value() == intent.enabled_);
}

TEST_CASE("T12.3 publishes immutable plugin slots and preserves intent across rollback", "[database][slots]")
{
    const DatabaseDirectory files;
    auto                    service{data::DatabaseService::open(files.data_directory())};
    REQUIRE(service);
    Probe                        db{files.database_path()};
    const domain::PluginId       id{"toneferry.local-file"};
    const data::PluginActivation disabled{{42}, false};
    const auto&                  pin{disabled.pinnedKey_};
    const data::PluginVersion    first{"1.0.0", "digest-a", "signer", "fingerprint", "{\"version\":1}"};
    const data::PluginVersion    second{"2.0.0", "digest-b", "signer", "fingerprint", "{\"version\":2}"};
    const data::PluginSlots      installed{first, std::nullopt};
    const data::PluginSlots      updated{second, first};
    REQUIRE_FALSE((*service)->load_plugin_slots(id, pin));
    REQUIRE((*service)->set_plugin_activation(id, disabled));
    REQUIRE((*service)->load_plugin_slots(id, pin).value() == data::PluginSlots{});
    CHECK_FALSE((*service)->switch_plugin_version(id, {}, {}, first));
    auto invalid{first};
    invalid.version_ = "../unsafe";
    CHECK_FALSE((*service)->switch_plugin_version(id, pin, {}, invalid));
    REQUIRE((*service)->switch_plugin_version(id, pin, {}, first));
    REQUIRE((*service)->load_plugin_slots(id, pin).value() == installed);
    SECTION("disabled upgrade and rollback survive restart")
    {
        REQUIRE((*service)->switch_plugin_version(id, pin, installed, second));
        service->reset();
        service = data::DatabaseService::open(files.data_directory());
        REQUIRE(service);
        REQUIRE((*service)->load_plugin_slots(id, pin).value() == updated);
        CHECK_FALSE((*service)->get_plugin_storage({id, second.version_, 100, 10}, "key"));
        REQUIRE((*service)->switch_plugin_version(id, pin, updated, first));
        const data::PluginSlots rolledBack{first, second};
        CHECK((*service)->load_plugin_slots(id, pin).value() == rolledBack);
        CHECK((*service)->load_plugin_activation(id).value() == disabled);
        REQUIRE((*service)->set_plugin_activation(id, {pin, true}));
        CHECK((*service)->get_plugin_storage({id, first.version_, 100, 10}, "key"));
        CHECK_FALSE((*service)->get_plugin_storage({id, second.version_, 100, 10}, "key"));
    }
    SECTION("restart after rollback rejects an upgrade based on the original single slot")
    {
        REQUIRE((*service)->switch_plugin_version(id, pin, installed, second));
        REQUIRE((*service)->switch_plugin_version(id, pin, updated, first));
        service->reset();
        service = data::DatabaseService::open(files.data_directory());
        REQUIRE(service);
        const data::PluginSlots rolledBack{first, second};
        REQUIRE((*service)->load_plugin_slots(id, pin).value() == rolledBack);

        /* en: The active version matches the initial install again. The previous slot distinguishes the stale request.
         * zh_CN: 活动版本再次与首次安装时相同，必须靠上一版本槽识别过期请求。 */
        const auto stale{(*service)->switch_plugin_version(id, pin, installed, second)};
        REQUIRE_FALSE(stale);
        CHECK(stale.error().code_ == domain::ErrorCode::Conflict);
        REQUIRE((*service)->load_plugin_slots(id, pin).value() == rolledBack);
        REQUIRE((*service)->switch_plugin_version(id, pin, rolledBack, second));
        CHECK((*service)->load_plugin_slots(id, pin).value() == updated);
        CHECK((*service)->load_plugin_activation(id).value() == disabled);
    }
    SECTION("stale requests, collisions and ignored writes leave no new rows")
    {
        const auto stale{(*service)->switch_plugin_version(id, pin, {}, second)};
        REQUIRE_FALSE(stale);
        CHECK(stale.error().code_ == domain::ErrorCode::Conflict);
        auto collision{first};
        collision.packageDigest_ = "other";
        CHECK_FALSE((*service)->switch_plugin_version(id, pin, installed, collision));
        db.execute("CREATE TRIGGER ignore_slot BEFORE UPDATE ON plugins BEGIN SELECT RAISE(IGNORE); END");
        CHECK_FALSE((*service)->switch_plugin_version(id, pin, installed, second));
        CHECK((*service)->load_plugin_slots(id, pin).value() == installed);
        CHECK(db.scalar("SELECT count(*) FROM plugin_versions") == "1");
    }
    SECTION("a stored package cannot redirect loading")
    {
        db.execute("UPDATE plugin_versions SET package_path='../other'");
        CHECK_FALSE((*service)->load_plugin_slots(id, pin));
        CHECK_FALSE((*service)->switch_plugin_version(id, pin, installed, second));
    }
}

TEST_CASE("T12.2 persists plugin activation without granting storage or rotating the signer", "[database][activation]")
{
    const DatabaseDirectory files;
    auto                    service{data::DatabaseService::open(files.data_directory())};
    REQUIRE(service);
    Probe                        db{files.database_path()};
    const domain::PluginId       id{"toneferry.local-file"};
    const data::PluginActivation disabled{
        {1, 2, 3},
        false
    };
    const data::PluginActivation enabled{disabled.pinnedKey_, true};
    REQUIRE_FALSE((*service)->load_plugin_activation(domain::PluginId{""}));
    CHECK_FALSE((*service)->load_plugin_activation(id).value());
    CHECK(db.scalar("SELECT count(*) FROM plugins") == "0");
    REQUIRE((*service)->set_plugin_activation(id, disabled));
    REQUIRE((*service)->set_plugin_activation(id, disabled));
    CHECK(db.scalar("SELECT state FROM plugins WHERE active_version IS NULL AND previous_version IS NULL") ==
          "disabled");
    CHECK(db.scalar("SELECT count(*) FROM plugin_versions") == "0");
    service->reset();
    service = data::DatabaseService::open(files.data_directory());
    REQUIRE(service);
    CHECK((*service)->load_plugin_activation(id).value() == disabled);
    const auto substituted{(*service)->set_plugin_activation(id, {{42}, true})};
    REQUIRE_FALSE(substituted);
    CHECK(substituted.error().code_ == domain::ErrorCode::Forbidden);
    CHECK((*service)->load_plugin_activation(id).value() == disabled);
    SECTION("activation preserves version slots, private values and all other plugins")
    {
        db.execute("DELETE FROM plugins");
        seed_installed_versions(db);
        const domain::PluginId         local{"local"};
        const data::PluginStorageScope scope{local, "v2", 100, 10};
        REQUIRE((*service)->apply_plugin_storage(scope, Changes{
                                                            {"value", Bytes{std::byte{41}}}
        }));
        REQUIRE((*service)->set_plugin_activation(local, {{}, false}));
        CHECK_FALSE((*service)->get_plugin_storage(scope, "value"));
        REQUIRE((*service)->set_plugin_activation(local, {{}, true}));
        CHECK((*service)->get_plugin_storage(scope, "value").value() == Bytes{std::byte{41}});
        CHECK(db.scalar("SELECT active_version||previous_version FROM plugins WHERE plugin_id='local'") == "v2v1");
        CHECK(db.scalar("SELECT state FROM plugins WHERE plugin_id='other'") == "enabled");
        REQUIRE((*service)->set_plugin_activation(id, enabled));
        CHECK((*service)->load_plugin_activation(id).value() == enabled);
        CHECK_FALSE((*service)->get_plugin_storage({id, "v2", 100, 10}, "key"));
    }
    SECTION("an ignored or aborted write does not turn into a successful receipt")
    {
        db.execute("CREATE TRIGGER ignore_enable BEFORE UPDATE ON plugins BEGIN SELECT RAISE(IGNORE); END");
        CHECK_FALSE((*service)->set_plugin_activation(id, enabled));
        db.execute("DROP TRIGGER ignore_enable; CREATE TRIGGER reject_enable AFTER UPDATE ON plugins BEGIN SELECT "
                   "RAISE(ABORT,'reject'); END");
        CHECK_FALSE((*service)->set_plugin_activation(id, enabled));
        CHECK((*service)->load_plugin_activation(id).value() == disabled);
        db.execute("DROP TRIGGER reject_enable");
        CHECK((*service)->set_plugin_activation(id, enabled));
    }
    SECTION("malformed intent or failed reads never fall back to enabled")
    {
        db.execute("UPDATE plugins SET state='other'");
        CHECK_FALSE((*service)->load_plugin_activation(id));
        CHECK_FALSE((*service)->set_plugin_activation(id, enabled));
        db.execute("ALTER TABLE plugins RENAME TO unavailable");
        CHECK_FALSE((*service)->load_plugin_activation(id));
    }
}

TEST_CASE("DB-06 storage requires a trusted active installation for reads and writes", "[database][plugin-storage]")
{
    const DatabaseDirectory files;
    auto                    service{data::DatabaseService::open(files.data_directory())};
    REQUIRE(service);
    Probe                    db{files.database_path()};
    data::PluginStorageScope scope{domain::PluginId{"local"}, "v2", 10, 2};
    SECTION("not installed")
    {
    }
    SECTION("not active")
    {
        seed_installed_versions(db);
        scope.version_ = "v1";
    }
    SECTION("not trusted")
    {
        seed_installed_versions(db);
        db.execute("UPDATE plugin_versions SET trust_state='UntrustedSigner'");
    }
    SECTION("disabled")
    {
        seed_installed_versions(db);
        db.execute("UPDATE plugins SET state='disabled'");
    }
    SECTION("zero permission")
    {
        seed_installed_versions(db);
        scope.maxKeys_ = 0;
    }
    const auto before{db.scalar("SELECT count(*) FROM plugins")};
    const auto read{(*service)->get_plugin_storage(scope, "x")};
    REQUIRE_FALSE(read);
    CHECK(read.error().code_ == domain::ErrorCode::Forbidden);
    CHECK_FALSE((*service)->list_plugin_storage(scope, ""));
    CHECK_FALSE((*service)->apply_plugin_storage(scope, Changes{
                                                            {"x", Bytes{}}
    }));
    CHECK(db.scalar("SELECT count(*) FROM plugins") == before);
    CHECK(db.scalar("SELECT count(*) FROM plugin_storage") == "0");
}

TEST_CASE("DB-06 storage isolates versions and plugins and persists binary values", "[database][plugin-storage]")
{
    const DatabaseDirectory files;
    auto                    service{data::DatabaseService::open(files.data_directory())};
    REQUIRE(service);
    Probe db{files.database_path()};
    seed_installed_versions(db);
    const data::PluginStorageScope local{domain::PluginId{"local"}, "v2", 3, 2};
    const data::PluginStorageScope other{domain::PluginId{"other"}, "v2", 3, 2};
    const Bytes                    payload{std::byte{0}, std::byte{0xff}, std::byte{7}};
    const std::string              key{"%_?'\0x", 6};
    REQUIRE((*service)->apply_plugin_storage(local, Changes{
                                                        {key,      payload},
                                                        {"unused", Bytes{}}
    }));
    REQUIRE((*service)->apply_plugin_storage(other, Changes{
                                                        {key, Bytes{}}
    }));
    service->reset();
    service = data::DatabaseService::open(files.data_directory());
    REQUIRE(service);
    const auto read{(*service)->get_plugin_storage(local, key)};
    REQUIRE(read);
    CHECK(*read == payload);
    const auto empty{(*service)->get_plugin_storage(other, key)};
    REQUIRE(empty);
    CHECK(*empty == Bytes{});
    const auto listed{(*service)->list_plugin_storage(local, "%_")};
    REQUIRE(listed);
    CHECK(*listed == std::vector{key});
    REQUIRE((*service)->apply_plugin_storage(local,
                                             Changes{
                                                 {"first",  payload     },
                                                 {key,      std::nullopt},
                                                 {"absent", std::nullopt}
    }));
    const auto missing{(*service)->get_plugin_storage(local, key)};
    REQUIRE(missing);
    CHECK_FALSE(missing->has_value());
    db.execute("UPDATE plugins SET active_version='v1',previous_version='v2' WHERE plugin_id='local'");
    CHECK_FALSE((*service)->get_plugin_storage(local, "first"));
    auto previous{local};
    previous.version_ = "v1";
    const auto old{(*service)->list_plugin_storage(previous, "")};
    REQUIRE(old);
    CHECK(old->empty());
    db.execute("UPDATE plugins SET active_version='v2',previous_version='v1' WHERE plugin_id='local'");
    const auto restored{(*service)->get_plugin_storage(local, "first")};
    REQUIRE(restored);
    CHECK(*restored == payload);
}

TEST_CASE("DB-06 storage rolls back an entire batch on quotas or SQL failure", "[database][plugin-storage]")
{
    const DatabaseDirectory files;
    auto                    service{data::DatabaseService::open(files.data_directory())};
    REQUIRE(service);
    Probe db{files.database_path()};
    seed_installed_versions(db);
    constexpr std::size_t          kLimit{256 * 1024};
    const data::PluginStorageScope scope{domain::PluginId{"local"}, "v2", kLimit, 2};
    REQUIRE((*service)->apply_plugin_storage(scope, Changes{
                                                        {"keep", Bytes(kLimit)}
    }));
    Changes changes{
        {"keep", std::nullopt},
        {"a",    Bytes{}     }
    };
    bool quota{true};
    SECTION("key count")
    {
        changes.push_back({"b", Bytes{}});
        changes.push_back({"c", Bytes{}});
    }
    SECTION("total bytes")
    {
        changes[1].value_ = Bytes(1);
        changes.push_back({"b", Bytes(kLimit)});
    }
    SECTION("one oversized value even if overwritten")
    {
        changes.push_back({"b", Bytes(kLimit + 1)});
        changes.push_back({"b", Bytes{}});
    }
    SECTION("statement failure")
    {
        quota = false;
        db.execute("CREATE TRIGGER reject_a BEFORE INSERT ON plugin_storage BEGIN SELECT RAISE(ABORT,'reject'); END");
    }
    SECTION("ignored delete of an existing key")
    {
        quota = false;
        db.execute("CREATE TRIGGER ignore_delete BEFORE DELETE ON plugin_storage BEGIN SELECT RAISE(IGNORE); END");
    }
    const auto failed{(*service)->apply_plugin_storage(scope, changes)};
    REQUIRE_FALSE(failed);
    if (quota)
    {
        CHECK(failed.error().safeDetails_.at("reason") == "StorageQuotaExceeded");
    }
    CHECK(db.scalar("SELECT key || ':' || value_size FROM plugin_storage") == "keep:262144");
    CHECK(db.scalar("SELECT active_version || ':' || previous_version FROM plugins WHERE plugin_id='local'") ==
          "v2:v1");
    db.execute("DROP TRIGGER IF EXISTS ignore_delete");
    REQUIRE((*service)->apply_plugin_storage(scope, Changes{
                                                        {"keep", std::nullopt}
    }));
}

TEST_CASE("DB-06 corrupt scoped storage cannot become an empty read or successful batch", "[database][plugin-storage]")
{
    const DatabaseDirectory files;
    auto                    service{data::DatabaseService::open(files.data_directory())};
    REQUIRE(service);
    Probe db{files.database_path()};
    seed_installed_versions(db);
    const data::PluginStorageScope scope{domain::PluginId{"local"}, "v2", 10, 3};
    db.execute("PRAGMA ignore_check_constraints=ON; INSERT INTO plugin_storage VALUES ('local','v2','ok',x'01',1,0),"
               "('local','v2','wrong',x'1234',1,0)");
    const auto read{(*service)->get_plugin_storage(scope, "ok")};
    REQUIRE_FALSE(read);
    CHECK(read.error().code_ == domain::ErrorCode::StorageFailure);
    CHECK_FALSE((*service)->list_plugin_storage(scope, "no match"));
    CHECK_FALSE((*service)->apply_plugin_storage(scope, Changes{
                                                            {"wrong", std::nullopt}
    }));
    CHECK(db.scalar("SELECT count(*) FROM plugin_storage") == "2");
}

TEST_CASE("DB-02 and DB-08 persist queue order across processes and reject stale writes", "[database][local-queue]")
{
    using tone_ferry::platform::arch::InstanceLock;
    const DatabaseDirectory directory;
    const auto              track{domain::TrackId{domain::Uuid::random_v4()}};
    const std::array        items{
        data::LocalQueueItem{domain::QueueItemId{domain::Uuid::random_v4()}, track},
        data::LocalQueueItem{domain::QueueItemId{domain::Uuid::random_v4()}, track}
    };
    {
        const auto lock{InstanceLock::acquire(directory.data_directory())};
        REQUIRE(lock);
        REQUIRE(data::DatabaseService::open(directory.data_directory()));
        Probe db{directory.database_path()};
        db.execute(("INSERT INTO tracks(track_id,title,version_json,created_at,updated_at) VALUES ('" +
                    track.value().to_string() + "','Fixture','{}',0,0)")
                       .c_str());
    }
    const auto run{[&](auto action) {
        const auto child{::fork()};
        if (child == 0)
        {
            const bool ok{[&] {
                const auto lock{InstanceLock::acquire(directory.data_directory())};
                if (!lock)
                    return false;
                const auto db{data::DatabaseService::open(directory.data_directory())};
                return db && action(**db);
            }()};
            ::_exit(ok ? 0 : 1);
        }
        REQUIRE(child > 0);
        int   status{};
        pid_t waited{};
        do
        {
            waited = ::waitpid(child, &status, 0);
        }
        while (waited < 0 && errno == EINTR);
        REQUIRE(waited == child);
        REQUIRE(WIFEXITED(status));
        REQUIRE(WEXITSTATUS(status) == 0);
    }};
    run([&](data::DatabaseService& db) {
        const auto before{db.load_local_queue()};
        if (!before || before->revision_ != 0 || !before->items_.empty() || before->current_)
            return false;
        const auto saved{db.replace_local_queue(items, items[1].id_, 0)};
        return saved && *saved == 1;
    });
    run([&](data::DatabaseService& db) {
        const auto stale{db.replace_local_queue({}, std::nullopt, 0)};
        const auto saved{db.load_local_queue()};
        return !stale && stale.error().code_ == domain::ErrorCode::Conflict && saved && saved->revision_ == 1 &&
               std::ranges::equal(saved->items_, items) && saved->current_ == items[1].id_;
    });
}

TEST_CASE("local queue replacement preserves retained metadata and rolls back on failure", "[database][local-queue]")
{
    const DatabaseDirectory directory;
    const auto              opened{data::DatabaseService::open(directory.data_directory())};
    REQUIRE(opened);
    auto&      db{**opened};
    Probe      sql{directory.database_path()};
    const auto track{domain::TrackId{domain::Uuid::random_v4()}};
    sql.execute(("INSERT INTO tracks(track_id,title,version_json,created_at,updated_at) VALUES ('" +
                 track.value().to_string() + "','Fixture','{}',0,0)")
                    .c_str());
    std::array items{
        data::LocalQueueItem{domain::QueueItemId{domain::Uuid::random_v4()}, track},
        data::LocalQueueItem{domain::QueueItemId{domain::Uuid::random_v4()}, track}
    };
    const auto saved{db.replace_local_queue(items, items[0].id_, 0)};
    REQUIRE(saved == 1);
    CHECK(sql.scalar("SELECT volume=1.0 AND last_nonzero_volume=0.5 AND muted=0 FROM queue_state") == "1");
    sql.execute("UPDATE queue_state SET volume=0.75, last_nonzero_volume=0.75, muted=1");
    sql.execute("UPDATE queue_items SET unavailable=1, origin='search', added_at=17 WHERE position=0");
    std::ranges::reverse(items);
    REQUIRE(db.replace_local_queue(items, items[1].id_, *saved) == 2);
    CHECK(sql.scalar("SELECT volume=0.75 AND last_nonzero_volume=0.75 AND muted=1 FROM queue_state") == "1");
    CHECK(sql.scalar("SELECT unavailable || ':' || origin || ':' || added_at FROM queue_items WHERE position=1") ==
          "1:search:17");

    const std::array duplicate{items[0], items[0]};
    const auto       repeated{db.replace_local_queue(duplicate, std::nullopt, 2)};
    REQUIRE_FALSE(repeated);
    CHECK(repeated.error().code_ == domain::ErrorCode::InvalidArgument);
    const auto missingCurrent{db.replace_local_queue({}, items[1].id_, 2)};
    REQUIRE_FALSE(missingCurrent);
    CHECK(missingCurrent.error().code_ == domain::ErrorCode::InvalidArgument);

    sql.execute("UPDATE queue_state SET shuffle=1; UPDATE queue_items SET shuffle_rank=position");
    const auto protectedQueue{db.replace_local_queue({}, std::nullopt, 2)};
    REQUIRE_FALSE(protectedQueue);
    CHECK(protectedQueue.error().code_ == domain::ErrorCode::InvalidState);
    sql.execute("UPDATE queue_state SET shuffle=0; UPDATE queue_items SET shuffle_rank=NULL");
    sql.execute(
        "INSERT INTO track_sources(source_id,track_id,provider_id,stable_id,quality_json,match_json,"
        "capabilities_json,availability,revision,updated_at) SELECT 'fixture-source',track_id,"
        "'toneferry.local-file','fixture','{}','{}','{}','available',0,0 FROM tracks;"
        "INSERT INTO queue_resume_checkpoint(queue_id,item_id,track_id,source_id,media_version_id,extent,position_ms) "
        "SELECT q.queue_id,q.current_item_id,i.track_id,'fixture-source','v1','full',125 "
        "FROM queue_state q JOIN queue_items i ON i.item_id=q.current_item_id");
    const auto checkpointQueue{db.replace_local_queue({}, std::nullopt, 2)};
    REQUIRE_FALSE(checkpointQueue);
    CHECK(checkpointQueue.error().code_ == domain::ErrorCode::InvalidState);
    CHECK(sql.scalar("SELECT position_ms FROM queue_resume_checkpoint") == "125");
    sql.execute("DELETE FROM queue_resume_checkpoint");

    const std::array invalid{
        items[0], data::LocalQueueItem{domain::QueueItemId{domain::Uuid::random_v4()},
                                       domain::TrackId{domain::Uuid::random_v4()}}
    };
    const auto failed{db.replace_local_queue(invalid, invalid[0].id_, 2)};
    REQUIRE_FALSE(failed);
    CHECK(failed.error().code_ == domain::ErrorCode::StorageFailure);
    const auto unchanged{db.load_local_queue()};
    REQUIRE(unchanged);
    CHECK(unchanged->revision_ == 2);
    CHECK(unchanged->current_ == items[1].id_);
    CHECK(std::ranges::equal(unchanged->items_, items));
    CHECK(sql.scalar("SELECT unavailable || ':' || origin || ':' || added_at FROM queue_items WHERE position=1") ==
          "1:search:17");

    REQUIRE(db.replace_local_queue({}, std::nullopt, 2) == 3);
    const auto empty{db.load_local_queue()};
    REQUIRE(empty);
    CHECK(empty->revision_ == 3);
    CHECK(empty->items_.empty());
    CHECK_FALSE(empty->current_);
}

TEST_CASE("DB-04 persisted local grants recheck the selected file and retain revocation", "[database][local-assets]")
{
    using tone_ferry::platform::arch::InstanceLock;
    const auto              make_host{[](data::DatabaseService& db) {
        using namespace tone_ferry::platform::arch;
        return make_local_file_host(
            LocalAssetStore{.stage_   = [&db](auto asset, const auto& owner, const auto& selection,
                                              const auto&) { return db.stage_local_asset(asset, owner, selection); },
                            .load_    = [&db](auto asset, const auto& owner,
                                              const auto&) { return db.load_active_local_asset(asset, owner); },
                            .revoked_ = [&db](auto asset, const auto& owner,
                                              const auto&) { return db.local_asset_revoked(asset, owner); },
                            .change_  = [&db](auto asset, const auto& owner, auto change,
                                              const auto&) { return db.change_local_asset(asset, owner, change); }});
    }};
    const DatabaseDirectory directory;
    const auto              lock{InstanceLock::acquire(directory.data_directory())};
    REQUIRE(lock);
    const auto path{directory.root() / "selected.flac"};
    std::ofstream{path} << "original";
    const domain::ProviderId            owner{"toneferry.local-file"};
    const auto                          operation{[&](const domain::ProviderId& provider) {
        return domain::OperationContext{.operationId_ = domain::OperationId{domain::Uuid::random_v4()},
                                        .deadline_    = domain::SteadyTimePoint::clock::now() + std::chrono::seconds{5},
                                        .cancellation_{},
                                        .retryBudget_{},
                                        .provider_ = provider};
    }};
    std::optional<domain::LocalAssetId> id;
    const domain::LocalAssetId          staged{domain::Uuid::random_v4()};
    std::optional<domain::LocalAssetId> pending;
    {
        const auto db{data::DatabaseService::open(directory.data_directory())};
        REQUIRE(db);
        const auto host{make_host(**db)};
        const auto grant{host->authorize({path, "Selected"}, operation(owner))};
        if (!grant)
            FAIL(grant.error().messageKey_);
        id = grant->asset_;
        const auto metadata{(*db)->load_active_local_asset(*id, owner)};
        REQUIRE(metadata);
        REQUIRE((*db)->stage_local_asset(staged, owner, *metadata));
        const auto pendingGrant{host->authorize({path, "Pending revoke"}, operation(owner))};
        REQUIRE(pendingGrant);
        pending = pendingGrant->asset_;
        REQUIRE((*db)->change_local_asset(*pending, owner, data::LocalAssetChange::Revoke));
    }
    {
        const auto db{data::DatabaseService::open(directory.data_directory())};
        REQUIRE(db);
        const auto host{make_host(**db)};
        for (const auto inactive : {staged, *pending})
        {
            const auto rejected{host->reissue_asset_ref(inactive, operation(owner))};
            REQUIRE_FALSE(rejected);
            CHECK(rejected.error().code_ == domain::ErrorCode::Forbidden);
        }
        REQUIRE(host->revoke_asset(*pending, operation(owner)));
        Probe rows{directory.database_path()};
        CHECK(rows.scalar("SELECT count(*) FROM local_assets WHERE authorization_state='revoked' AND "
                          "path_hint='' AND device_id IS NULL AND inode IS NULL") == "1");
        const auto foreign{host->reissue_asset_ref(*id, operation(domain::ProviderId{"fixture.other"}))};
        REQUIRE_FALSE(foreign);
        CHECK(foreign.error().code_ == domain::ErrorCode::Forbidden);
        auto       ctx{operation(owner)};
        const auto ref{host->reissue_asset_ref(*id, ctx)};
        REQUIRE(ref);
        const auto described{host->describe(*ref, ctx)};
        REQUIRE(described);
        CHECK(described->displayName_ == "Selected");
        const auto renamed{directory.root() / "original.flac"};
        fs::rename(path, renamed);
        const auto missing{host->reissue_asset_ref(*id, operation(owner))};
        REQUIRE_FALSE(missing);
        CHECK(missing.error().code_ == domain::ErrorCode::NotFound);
        fs::create_symlink(renamed, path);
        const auto symlink{host->reissue_asset_ref(*id, operation(owner))};
        REQUIRE_FALSE(symlink);
        CHECK(symlink.error().code_ == domain::ErrorCode::Forbidden);
        REQUIRE(fs::remove(path));
        std::ofstream{path} << "replacement";
        const auto replaced{host->reissue_asset_ref(*id, operation(owner))};
        REQUIRE_FALSE(replaced);
        CHECK(replaced.error().code_ == domain::ErrorCode::IntegrityFailure);
        REQUIRE(fs::remove(path));
        REQUIRE(host->revoke_asset(*id, operation(owner)));
    }
    fs::rename(directory.root() / "original.flac", path);
    const auto db{data::DatabaseService::open(directory.data_directory())};
    REQUIRE(db);
    const auto host{make_host(**db)};
    const auto revoked{host->reissue_asset_ref(*id, operation(owner))};
    REQUIRE_FALSE(revoked);
    CHECK(revoked.error().code_ == domain::ErrorCode::Forbidden);
    REQUIRE(host->revoke_asset(*id, operation(owner)));
    const auto fresh{host->authorize({path, "Selected again"}, operation(owner))};
    REQUIRE(fresh);
    CHECK(fresh->asset_ != *id);
}

TEST_CASE("DB-12 recent tracks use the latest event per ID before the fifty-row limit", "[database][local-library]")
{
    const DatabaseDirectory directory;
    const auto              opened{data::DatabaseService::open(directory.data_directory())};
    REQUIRE(opened);
    auto& db{**opened};
    Probe sql{directory.database_path()};
    /* en: Tracks 1 and 52 share a title and a timestamp. Replaying 52 breaks the tie, while a late
       insert with an older timestamp must not promote track 2.
       zh_CN: 曲目 1 和 52 同名且最后播放时间相同。再次播放 52 决定并列顺序，
       而最后写入的较早事件不能把曲目 2 提到前面。 */
    sql.execute(R"sql(
        WITH RECURSIVE seq(n) AS (SELECT 1 UNION ALL SELECT n+1 FROM seq WHERE n<52)
        INSERT INTO tracks(track_id,title,version_json,created_at,updated_at)
        SELECT printf('00000000-0000-4000-8000-%012d',n),
               CASE WHEN n IN (1,52) THEN 'Same' ELSE 'Track '||n END,'{}',n,n FROM seq;
        INSERT INTO play_history(history_id,track_id,started_at,listened_ms,completion,result)
        SELECT 'event-'||created_at,track_id,created_at,0,0,'started' FROM tracks ORDER BY created_at;
        INSERT INTO play_history(history_id,track_id,started_at,listened_ms,completion,result) VALUES
          ('repeat-1','00000000-0000-4000-8000-000000000001',52,0,0,'started'),
          ('repeat-52','00000000-0000-4000-8000-000000000052',52,0,0,'started'),
          ('older-2','00000000-0000-4000-8000-000000000002',0,0,0,'started');
    )sql");
    const auto events{db.load_local_library()};
    REQUIRE(events);
    REQUIRE(events->recentPlays_.size() == 50);
    CHECK(events->recentPlays_[0].track_ == events->recentPlays_[2].track_);
    CHECK(events->recentPlays_[0].track_ != events->recentPlays_[1].track_);

    constexpr auto kTracks{data::RecentPlayView::DistinctTracks};
    const auto     checkTracks{[](const auto& result) {
        REQUIRE(result);
        const auto& tracks{result->recentPlays_};
        REQUIRE(tracks.size() == 50);
        CHECK(tracks.front().track_.value().to_string() == "00000000-0000-4000-8000-000000000052");
        CHECK(tracks[1].track_.value().to_string() == "00000000-0000-4000-8000-000000000001");
        CHECK(tracks.front().title_ == tracks[1].title_);
        for (std::size_t i{2}; i < tracks.size(); ++i)
            CHECK(tracks[i].title_ == "Track " + std::to_string(53 - i));
    }};
    const auto     tracks{db.load_local_library(kTracks)};
    checkTracks(tracks);
    const auto favorite{db.set_local_favorite(tracks->recentPlays_.front().track_, true, kTracks)};
    checkTracks(favorite);
    REQUIRE(favorite->favorites_.size() == 1);
    const auto disabled{db.set_play_history_enabled(false, favorite->settingsRevision_, kTracks)};
    checkTracks(disabled);
    CHECK_FALSE(disabled->recordPlayHistory_);
    CHECK(sql.scalar("SELECT count(*) FROM play_history") == "55");
    const auto cleared{db.clear_play_history()};
    REQUIRE(cleared);
    CHECK(cleared->recentPlays_.empty());
    CHECK(cleared->favorites_.size() == 1);
    CHECK(sql.scalar("SELECT count(*) FROM play_history") == "0");
}

TEST_CASE("DB-12 local playback history respects privacy and clears independently", "[database][local-library]")
{
    const DatabaseDirectory directory;
    auto                    opened{data::DatabaseService::open(directory.data_directory())};
    REQUIRE(opened);
    const domain::ProviderId        owner{"toneferry.local-file"};
    const domain::LocalAssetId      asset{domain::Uuid::random_v4()};
    const domain::SourceId          source{domain::Uuid::random_v4()};
    const domain::PlaybackSessionId first{domain::Uuid::random_v4()};
    const domain::PlaybackSessionId second{domain::Uuid::random_v4()};
    const data::LocalQueueItem      item{domain::QueueItemId{domain::Uuid::random_v4()},
                                         domain::TrackId{domain::Uuid::random_v4()}};
    auto&                           db{**opened};
    const auto                      initial{db.load_local_library()};
    REQUIRE(initial);
    CHECK(initial->recordPlayHistory_);
    CHECK(initial->favorites_.empty());
    CHECK(initial->recentPlays_.empty());
    REQUIRE(db.stage_local_asset(asset, owner, {directory.root() / "selected.flac", "Saved title", "1", "2", 100, 0}));
    REQUIRE(db.change_local_asset(asset, owner, data::LocalAssetChange::Activate));
    REQUIRE(db.insert_local_playback(item, asset, source, owner, 0,
                                     domain::SteadyTimePoint::clock::now() + std::chrono::seconds{5})
                .value()
                .revision_ == 1);
    REQUIRE(db.set_local_favorite(item.track_, true));
    REQUIRE(db.set_local_favorite(item.track_, true));
    REQUIRE(db.record_local_play(first, item.track_, domain::SourceId{domain::Uuid::random_v4()}));
    const auto withoutSource{db.load_local_library()};
    REQUIRE(withoutSource);
    CHECK(withoutSource->recentPlays_.empty());
    REQUIRE(db.record_local_play(first, item.track_, source));
    REQUIRE(db.record_local_play(first, item.track_, source));

    Probe sql{directory.database_path()};
    sql.execute("INSERT INTO search_history VALUES('query','query',0,1)");
    const auto font{db.set_font_scale(125, initial->settingsRevision_)};
    REQUIRE(font);
    const auto stale{db.set_play_history_enabled(false, initial->settingsRevision_)};
    REQUIRE_FALSE(stale);
    CHECK(stale.error().code_ == domain::ErrorCode::Conflict);
    const auto disabled{db.set_play_history_enabled(false, font->revision_)};
    REQUIRE(disabled);
    CHECK_FALSE(disabled->recordPlayHistory_);
    REQUIRE(db.record_local_play(second, item.track_, source));
    opened->reset();

    const auto reopened{data::DatabaseService::open(directory.data_directory())};
    REQUIRE(reopened);
    const auto restored{(*reopened)->load_local_library()};
    REQUIRE(restored);
    CHECK_FALSE(restored->recordPlayHistory_);
    CHECK(restored->settingsRevision_ == disabled->settingsRevision_);
    REQUIRE(restored->favorites_.size() == 1);
    CHECK(restored->favorites_.front().track_ == item.track_);
    CHECK(restored->favorites_.front().title_ == "Saved title");
    REQUIRE(restored->recentPlays_.size() == 1);
    CHECK(restored->recentPlays_.front().track_ == item.track_);
    CHECK(sql.scalar("SELECT count(*) FROM play_history") == "1");

    const auto cleared{(*reopened)->clear_play_history()};
    REQUIRE(cleared);
    CHECK(cleared->recentPlays_.empty());
    CHECK(cleared->favorites_.size() == 1);
    CHECK_FALSE(cleared->recordPlayHistory_);
    CHECK(sql.scalar("SELECT count(*) FROM search_history") == "1");
    const auto queue{(*reopened)->load_local_queue()};
    REQUIRE(queue);
    CHECK(queue->current_ == item.id_);
    CHECK(queue->revision_ == 1);
    const auto fontAfter{(*reopened)->load_font_scale()};
    REQUIRE(fontAfter);
    CHECK(fontAfter->percent_ == 125);

    REQUIRE((*reopened)->set_play_history_enabled(true, cleared->settingsRevision_));
    REQUIRE((*reopened)->record_local_play(second, item.track_, source));
    const auto removed{(*reopened)->set_local_favorite(item.track_, false)};
    REQUIRE(removed);
    CHECK(removed->favorites_.empty());
    CHECK(removed->recentPlays_.size() == 1);

    SECTION("a malformed preference prevents recording")
    {
        sql.execute("UPDATE settings SET value_json='\"true\"' WHERE key='privacy.recordPlayHistory'");
        const auto malformed{(*reopened)->record_local_play(first, item.track_, source)};
        REQUIRE_FALSE(malformed);
        CHECK(malformed.error().code_ == domain::ErrorCode::StorageFailure);
        CHECK(sql.scalar("SELECT count(*) FROM play_history") == "1");
    }
    SECTION("retention removes the oldest records in the append transaction")
    {
        sql.execute("WITH RECURSIVE seq(n) AS (SELECT 1 UNION ALL SELECT n+1 FROM seq WHERE n<10000) "
                    "INSERT INTO play_history(history_id,track_id,started_at,listened_ms,completion,result) "
                    "SELECT 'fixture-'||n,track_id,n,0,0,'started' FROM tracks CROSS JOIN seq");
        REQUIRE((*reopened)->record_local_play(first, item.track_, source));
        CHECK(sql.scalar("SELECT count(*) FROM play_history") == "10000");
        CHECK(sql.scalar("SELECT min(started_at) FROM play_history") == "3");
        const auto latest{(*reopened)->load_local_library()};
        REQUIRE(latest);
        CHECK(latest->recentPlays_.size() == 50);
        const auto tracks{(*reopened)->load_local_library(data::RecentPlayView::DistinctTracks)};
        REQUIRE(tracks);
        REQUIRE(tracks->recentPlays_.size() == 1);
        CHECK(tracks->recentPlays_.front().track_ == item.track_);
    }
}

TEST_CASE("checkpoint writes preserve queue revision and roll back on failure",
          "[database][local-queue][checkpoint-write]")
{
    const DatabaseDirectory directory;
    const auto              opened{data::DatabaseService::open(directory.data_directory())};
    REQUIRE(opened);
    auto& db{**opened};
    Probe sql{directory.database_path()};
    sql.execute("INSERT INTO tracks(track_id,title,version_json,created_at,updated_at) "
                "VALUES('00000000-0000-4000-8000-000000000001','Saved','{}',0,0),"
                "('00000000-0000-4000-8000-000000000002','Other','{}',0,0);"
                "INSERT INTO track_sources(source_id,track_id,provider_id,stable_id,quality_json,match_json,"
                "capabilities_json,availability,revision,updated_at) VALUES"
                "('00000000-0000-4000-8000-000000000003','00000000-0000-4000-8000-000000000001',"
                "'toneferry.local-file','saved','{}','{}','{}','available',0,0),"
                "('00000000-0000-4000-8000-000000000004','00000000-0000-4000-8000-000000000002',"
                "'toneferry.local-file','other','{}','{}','{}','available',0,0)");
    const data::LocalQueueItem item{domain::QueueItemId{domain::Uuid::random_v4()},
                                    domain::TrackId{*domain::Uuid::parse("00000000-0000-4000-8000-000000000001")}};
    REQUIRE(db.replace_local_queue(std::array{item}, item.id_, 0) == 1);
    const auto                 deadline{domain::SteadyTimePoint::clock::now() + std::chrono::seconds{5}};
    data::LocalQueueCheckpoint checkpoint{
        domain::SourceId{*domain::Uuid::parse("00000000-0000-4000-8000-000000000003")},
        {.extent_ = domain::MediaExtent::FullTrack, .version_ = domain::MediaVersionId{domain::Uuid::random_v4()}},
        500
    };
    REQUIRE(db.save_local_queue_checkpoint(item, 1, checkpoint, deadline));
    auto loaded{db.load_local_queue()};
    REQUIRE(loaded);
    CHECK(loaded->revision_ == 1);
    REQUIRE(loaded->checkpoint_);
    CHECK(loaded->checkpoint_->edition_ == checkpoint.edition_);
    CHECK(loaded->checkpoint_->positionMs_ == 500);

    const auto stale{db.save_local_queue_checkpoint(item, 0, std::nullopt, deadline)};
    REQUIRE_FALSE(stale);
    CHECK(stale.error().code_ == domain::ErrorCode::Conflict);
    auto other{item};
    other.id_ = domain::QueueItemId{domain::Uuid::random_v4()};
    CHECK_FALSE(db.save_local_queue_checkpoint(other, 1, std::nullopt, deadline));
    CHECK_FALSE(db.save_local_queue_checkpoint(item, 1, std::nullopt, domain::SteadyTimePoint::min()));
    const domain::CancellationToken cancellation;
    cancellation.cancel();
    const auto cancelled{db.save_local_queue_checkpoint(item, 1, std::nullopt, deadline, cancellation.observe())};
    REQUIRE_FALSE(cancelled);
    CHECK(cancelled.error().code_ == domain::ErrorCode::Cancelled);
    auto wrongSource{checkpoint};
    wrongSource.source_ = domain::SourceId{*domain::Uuid::parse("00000000-0000-4000-8000-000000000004")};
    CHECK_FALSE(db.save_local_queue_checkpoint(item, 1, wrongSource, deadline));
    auto preview{checkpoint};
    preview.edition_.extent_       = domain::MediaExtent::Preview;
    preview.edition_.previewEndMs_ = 499;
    CHECK_FALSE(db.save_local_queue_checkpoint(item, 1, preview, deadline));
    sql.execute("CREATE TRIGGER reject_checkpoint BEFORE UPDATE ON queue_resume_checkpoint "
                "BEGIN SELECT RAISE(ABORT,'fixture'); END");
    checkpoint.positionMs_ = 700;
    CHECK_FALSE(db.save_local_queue_checkpoint(item, 1, checkpoint, deadline));
    CHECK(sql.scalar("SELECT position_ms FROM queue_resume_checkpoint") == "500");
    sql.execute("DROP TRIGGER reject_checkpoint");
    preview.edition_.previewEndMs_ = 800;
    preview.edition_.variant_      = domain::VariantId{domain::Uuid::random_v4()};
    REQUIRE(db.save_local_queue_checkpoint(item, 1, preview, deadline));
    loaded = db.load_local_queue();
    REQUIRE(loaded);
    REQUIRE(loaded->checkpoint_);
    CHECK(loaded->checkpoint_->source_ == preview.source_);
    CHECK(loaded->checkpoint_->edition_ == preview.edition_);
    REQUIRE(db.save_local_queue_checkpoint(item, 1, std::nullopt, deadline));
    CHECK(sql.scalar("SELECT count(*) FROM queue_resume_checkpoint") == "0");
}

TEST_CASE("local playback inserts only a verified selection and preserves the queue atomically",
          "[database][local-queue][local-selection-write]")
{
    const DatabaseDirectory directory;
    const auto              opened{data::DatabaseService::open(directory.data_directory())};
    REQUIRE(opened);
    auto&                    db{**opened};
    Probe                    sql{directory.database_path()};
    const domain::ProviderId owner{"toneferry.local-file"};
    const auto               makeAsset{[&] {
        const domain::LocalAssetId asset{domain::Uuid::random_v4()};
        REQUIRE(db.stage_local_asset(asset, owner, {directory.root() / "selected.flac", "Selected", "1", "2", 100, 0}));
        REQUIRE(db.change_local_asset(asset, owner, data::LocalAssetChange::Activate));
        return asset;
    }};
    const auto               makeItem{[] {
        return data::LocalQueueItem{domain::QueueItemId{domain::Uuid::random_v4()},
                                    domain::TrackId{domain::Uuid::random_v4()}};
    }};
    const auto               first{makeItem()};
    const auto               asset{makeAsset()};
    const domain::SourceId   source{domain::Uuid::random_v4()};
    const auto               deadline{domain::SteadyTimePoint::clock::now() + std::chrono::seconds{5}};
    REQUIRE(db.insert_local_playback(first, asset, source, owner, 0, deadline).value().revision_ == 1);
    const auto last{makeItem()};
    REQUIRE(db.insert_local_playback(last, makeAsset(), domain::SourceId{domain::Uuid::random_v4()}, owner, 1, deadline)
                .value()
                .revision_ == 2);
    sql.execute("UPDATE queue_state SET current_item_id=(SELECT item_id FROM queue_items WHERE position=0), "
                "volume=0.75,muted=1,repeat_mode='all'");
    const data::LocalQueueCheckpoint position{
        source,
        {.extent_ = domain::MediaExtent::FullTrack, .version_ = domain::MediaVersionId{domain::Uuid::random_v4()}},
        500
    };
    REQUIRE(db.save_local_queue_checkpoint(first, 2, position, deadline));
    const auto             next{makeItem()};
    const auto             nextAsset{makeAsset()};
    const domain::SourceId nextSource{domain::Uuid::random_v4()};
    const auto             stale{db.insert_local_playback(next, nextAsset, nextSource, owner, 1, deadline)};
    REQUIRE_FALSE(stale);
    CHECK(stale.error().code_ == domain::ErrorCode::Conflict);
    CHECK_FALSE(db.insert_local_playback(next, nextAsset, nextSource, domain::ProviderId{"other"}, 2, deadline));
    const domain::CancellationToken cancelled;
    cancelled.cancel();
    CHECK_FALSE(db.insert_local_playback(next, nextAsset, nextSource, owner, 2, deadline, cancelled.observe()));
    sql.execute("CREATE TRIGGER reject_item BEFORE INSERT ON queue_items BEGIN SELECT RAISE(ABORT,'fixture'); END");
    CHECK_FALSE(db.insert_local_playback(next, nextAsset, nextSource, owner, 2, deadline));
    CHECK(sql.scalar("SELECT count(*) FROM tracks") == "2");
    CHECK(sql.scalar("SELECT count(*) FROM track_sources") == "2");
    auto snapshot{db.load_local_queue()};
    REQUIRE(snapshot);
    CHECK(snapshot->revision_ == 2);
    CHECK(snapshot->current_ == first.id_);
    REQUIRE(snapshot->checkpoint_);
    CHECK(snapshot->checkpoint_->positionMs_ == 500);
    sql.execute("DROP TRIGGER reject_item; UPDATE queue_state SET shuffle=1");
    CHECK_FALSE(db.insert_local_playback(next, nextAsset, nextSource, owner, 2, deadline));
    sql.execute("UPDATE queue_state SET shuffle=0");
    REQUIRE(db.insert_local_playback(next, nextAsset, nextSource, owner, 2, deadline).value().revision_ == 3);
    snapshot = db.load_local_queue();
    REQUIRE(snapshot);
    REQUIRE(snapshot->items_.size() == 3);
    CHECK(snapshot->items_[0].id_ == first.id_);
    CHECK(snapshot->items_[1].id_ == next.id_);
    CHECK(snapshot->items_[2].id_ == last.id_);
    CHECK(snapshot->items_[0].selection_);
    CHECK(snapshot->items_[1].selection_->stableId_ == nextAsset.value().to_string());
    CHECK(snapshot->items_[2].selection_);
    CHECK(snapshot->current_ == next.id_);
    CHECK(snapshot->revision_ == 3);
    CHECK_FALSE(snapshot->checkpoint_);
    REQUIRE(snapshot->selection_);
    CHECK(snapshot->selection_->stableId_ == nextAsset.value().to_string());
    CHECK(snapshot->selection_->source_ == nextSource);
    CHECK(sql.scalar("SELECT volume=0.75 AND muted=1 AND repeat_mode='all' FROM queue_state") == "1");

    const data::LocalQueueCheckpoint currentPosition{
        nextSource,
        {.extent_ = domain::MediaExtent::FullTrack, .version_ = domain::MediaVersionId{domain::Uuid::random_v4()}},
        900
    };
    REQUIRE(db.save_local_queue_checkpoint(next, 3, currentPosition, deadline));
    const auto appended{makeItem()};
    const auto appendedSource{domain::SourceId{domain::Uuid::random_v4()}};
    REQUIRE(db.insert_local_playback(appended, makeAsset(), appendedSource, owner, 3, deadline, {},
                                     data::LocalQueueInsertMode::Append)
                .value()
                .revision_ == 4);
    snapshot = db.load_local_queue();
    REQUIRE(snapshot);
    CHECK(snapshot->current_ == next.id_);
    REQUIRE(snapshot->checkpoint_);
    CHECK(snapshot->checkpoint_->source_ == currentPosition.source_);
    CHECK(snapshot->checkpoint_->edition_ == currentPosition.edition_);
    CHECK(snapshot->checkpoint_->positionMs_ == currentPosition.positionMs_);
    CHECK(snapshot->items_.back().id_ == appended.id_);

    const auto playNext{makeItem()};
    const auto playNextSource{domain::SourceId{domain::Uuid::random_v4()}};
    REQUIRE(db.insert_local_playback(playNext, makeAsset(), playNextSource, owner, 4, deadline, {},
                                     data::LocalQueueInsertMode::Next)
                .value()
                .revision_ == 5);
    snapshot = db.load_local_queue();
    REQUIRE(snapshot);
    REQUIRE(snapshot->items_.size() == 5);
    CHECK(snapshot->items_[2].id_ == playNext.id_);
    CHECK(snapshot->current_ == next.id_);
    REQUIRE(snapshot->checkpoint_);
    CHECK(snapshot->checkpoint_->source_ == currentPosition.source_);
    CHECK(snapshot->checkpoint_->edition_ == currentPosition.edition_);
    CHECK(snapshot->checkpoint_->positionMs_ == currentPosition.positionMs_);
    CHECK(snapshot->items_[2].selection_->source_ == playNextSource);

    const auto staleRemoval{db.edit_local_queue_selection(next.id_, playNext.id_, 4, deadline)};
    REQUIRE_FALSE(staleRemoval);
    CHECK(staleRemoval.error().code_ == domain::ErrorCode::Conflict);
    snapshot = db.load_local_queue();
    REQUIRE(snapshot);
    CHECK(snapshot->revision_ == 5);
    CHECK(snapshot->current_ == next.id_);
    CHECK(snapshot->items_.size() == 5);
    REQUIRE(snapshot->checkpoint_);
    CHECK(snapshot->checkpoint_->positionMs_ == 900);

    const auto selected{db.edit_local_queue_selection(playNext.id_, std::nullopt, 5, deadline)};
    REQUIRE(selected);
    CHECK(selected->current_ == playNext.id_);
    CHECK(selected->revision_ == 6);
    CHECK_FALSE(selected->checkpoint_);
    sql.execute("CREATE TRIGGER reject_current_delete BEFORE DELETE ON queue_items "
                "WHEN OLD.item_id=(SELECT current_item_id FROM queue_state WHERE queue_id=OLD.queue_id) "
                "BEGIN SELECT RAISE(ABORT,'release current item first'); END");
    const auto removed{db.edit_local_queue_selection(last.id_, playNext.id_, 6, deadline)};
    REQUIRE(removed);
    CHECK(removed->current_ == last.id_);
    CHECK(removed->revision_ == 7);
    REQUIRE(removed->items_.size() == 4);
    CHECK(removed->items_[2].id_ == last.id_);
    CHECK(removed->items_[3].id_ == appended.id_);

    sql.execute("UPDATE local_assets SET authorization_state='revoked' WHERE asset_id IN "
                "(SELECT s.stable_id FROM track_sources s JOIN queue_items q ON q.selected_source_id=s.source_id "
                "WHERE q.queue_id='local' AND q.position=3)");
    const auto availability{db.load_local_queue()};
    REQUIRE(availability);
    CHECK(availability->items_.back().id_ == appended.id_);
    CHECK(availability->items_.back().unavailable_);
    CHECK_FALSE(availability->items_[2].unavailable_);
    SECTION("clearing the confirmed revision rolls back a rejected deletion")
    {
        auto checkpoint{currentPosition};
        REQUIRE(availability->items_[2].selection_);
        checkpoint.source_ = availability->items_[2].selection_->source_;
        REQUIRE(db.save_local_queue_checkpoint(last, 7, checkpoint, deadline));
        const auto staleClear{db.clear_local_queue(6, deadline)};
        REQUIRE_FALSE(staleClear);
        CHECK(staleClear.error().code_ == domain::ErrorCode::Conflict);
        sql.execute("CREATE TRIGGER reject_clear BEFORE DELETE ON queue_items "
                    "BEGIN SELECT RAISE(ABORT,'deny clear'); END");
        REQUIRE_FALSE(db.clear_local_queue(7, deadline));
        const auto intact{db.load_local_queue()};
        REQUIRE(intact);
        CHECK(intact->revision_ == 7);
        CHECK(intact->items_ == availability->items_);
        CHECK(intact->current_ == last.id_);
        REQUIRE(intact->checkpoint_);
        CHECK(intact->checkpoint_->positionMs_ == 900);
        sql.execute("DROP TRIGGER reject_clear");
        const auto tracks{sql.scalar("SELECT count(*) FROM tracks")};
        const auto cleared{db.clear_local_queue(7, deadline)};
        REQUIRE(cleared);
        CHECK(cleared->revision_ == 8);
        CHECK(cleared->items_.empty());
        CHECK_FALSE(cleared->current_);
        CHECK_FALSE(cleared->checkpoint_);
        CHECK(cleared->options_ == intact->options_);
        CHECK(sql.scalar("SELECT count(*) FROM tracks") == tracks);
    }

    SECTION("an open batch commits in order or restores the entire previous queue")
    {
        const auto shuffled{db.update_local_playback_options({.shuffle_ = true}, 7, deadline)};
        REQUIRE(shuffled);
        const auto head{makeItem()};
        const auto firstAsset{makeAsset()};
        const auto second{makeAsset()};
        const auto third{makeAsset()};
        const auto openBatch{[&](domain::LocalAssetId finalAsset) {
            const std::array tail{second, finalAsset};
            return db.insert_local_playback(head, firstAsset, domain::SourceId{firstAsset.value()}, owner, 8, deadline,
                                            {}, data::LocalQueueInsertMode::PlayNow, tail);
        }};
        const auto count{sql.scalar("SELECT count(*) FROM tracks")};
        CHECK_FALSE(openBatch(domain::LocalAssetId{domain::Uuid::random_v4()}));
        const auto unchanged{db.load_local_queue()};
        REQUIRE(unchanged);
        CHECK(unchanged->revision_ == 8);
        CHECK(unchanged->items_ == shuffled->items_);
        CHECK(unchanged->current_ == last.id_);
        CHECK(sql.scalar("SELECT count(*) FROM tracks") == count);
        const auto inserted{openBatch(third)};
        REQUIRE(inserted);
        REQUIRE(inserted->items_.size() == 7);
        CHECK(inserted->revision_ == 9);
        CHECK(inserted->current_ == head.id_);
        CHECK(inserted->items_[3].id_ == head.id_);
        CHECK(inserted->items_[6].id_ == appended.id_);
        const std::array expected{firstAsset, second, third};
        for (std::size_t i{}; i < expected.size(); ++i)
        {
            const auto& row{inserted->items_[3 + i]};
            REQUIRE(row.selection_);
            CHECK(row.selection_->stableId_ == expected[i].value().to_string());
            CHECK(row.shuffleRank_ == static_cast<std::int64_t>(i + 1));
        }
    }
    SECTION("shuffle commits ranks and preserves list order through insertion and removal")
    {
        auto shuffled = db.update_local_playback_options({.shuffle_ = true}, 7, deadline);
        REQUIRE(shuffled);
        CHECK(shuffled->revision_ == 8);
        CHECK(shuffled->items_ == availability->items_);
        CHECK(shuffled->items_[2].shuffleRank_ == 0);
        const auto child = makeItem();
        auto inserted = db.insert_local_playback(child, makeAsset(), domain::SourceId{domain::Uuid::random_v4()}, owner,
                                                 8, deadline, {}, data::LocalQueueInsertMode::Next);
        REQUIRE(inserted);
        CHECK(inserted->items_[3].id_ == child.id_);
        CHECK(inserted->items_[3].shuffleRank_ == 1);
        auto erased = db.edit_local_queue_selection(last.id_, child.id_, 9, deadline);
        REQUIRE(erased);
        CHECK(erased->items_ == availability->items_);
        sql.execute("DROP TRIGGER reject_current_delete");
        auto reopened = data::DatabaseService::open(directory.data_directory());
        REQUIRE(reopened);
        auto restored = (*reopened)->load_local_queue();
        REQUIRE(restored);
        for (std::size_t i{}; i < erased->items_.size(); ++i)
            CHECK(restored->items_[i].shuffleRank_ == erased->items_[i].shuffleRank_);
        CHECK_FALSE(db.update_local_playback_options({.shuffle_ = false}, 9, deadline));
        auto off = db.update_local_playback_options({.shuffle_ = false}, 10, deadline);
        REQUIRE(off);
        CHECK(std::ranges::none_of(off->items_, [](const auto& row) { return row.shuffleRank_.has_value(); }));
    }
    SECTION("favorite reselect preserves queue bindings and rejects stale source insertion")
    {
        REQUIRE(db.set_local_favorite(last.track_, true));
        const auto before{db.local_favorite_source(last.track_, owner)};
        REQUIRE(before);
        const auto                     replacement{makeAsset()};
        const domain::OperationContext request{.operationId_  = domain::OperationId{domain::Uuid::random_v4()},
                                               .deadline_     = deadline,
                                               .cancellation_ = {},
                                               .retryBudget_  = {},
                                               .provider_     = owner};
        const auto                     stale = db.reselect_local_favorite(last.track_, replacement, owner, 6, request);
        REQUIRE_FALSE(stale);
        CHECK(stale.error().code_ == domain::ErrorCode::Conflict);
        const auto unchanged{db.local_favorite_source(last.track_, owner)};
        REQUIRE(unchanged);
        CHECK(*unchanged == *before);
        auto cancelled{request};
        cancelled.cancellation_ = request.cancellation_.child();
        cancelled.cancellation_.cancel();
        const auto rejected{db.reselect_local_favorite(last.track_, replacement, owner, 7, cancelled)};
        REQUIRE_FALSE(rejected);
        CHECK(rejected.error().code_ == domain::ErrorCode::Cancelled);
        const auto reselected = db.reselect_local_favorite(last.track_, replacement, owner, 7, request);
        REQUIRE(reselected);
        CHECK(reselected->revision_ == 7);
        CHECK(reselected->items_ == availability->items_);
        CHECK(reselected->items_[2].selection_ == *before);
        const auto fresh{db.local_favorite_source(last.track_, owner)};
        REQUIRE(fresh);
        CHECK(fresh->source_ == domain::SourceId{replacement.value()});
        const data::LocalQueueItem entry{domain::QueueItemId{domain::Uuid::random_v4()}, last.track_};
        const auto                 previousAsset{domain::Uuid::parse(before->stableId_)};
        REQUIRE(previousAsset);
        const auto obsolete =
            db.insert_local_playback(entry, domain::LocalAssetId{*previousAsset}, before->source_, owner, 7, deadline,
                                     {}, data::LocalQueueInsertMode::AppendFavorite);
        REQUIRE_FALSE(obsolete);
        CHECK(obsolete.error().code_ == domain::ErrorCode::Conflict);
        const auto queued = db.insert_local_playback(entry, replacement, fresh->source_, owner, 7, deadline, {},
                                                     data::LocalQueueInsertMode::AppendFavorite);
        REQUIRE(queued);
        CHECK(queued->items_.back().selection_ == *fresh);
        CHECK(queued->current_ == last.id_);
    }
    SECTION("storage rejection and invalid gain preserve the committed options")
    {
        sql.execute("CREATE TRIGGER no_rank BEFORE UPDATE OF shuffle_rank ON queue_items BEGIN SELECT "
                    "RAISE(ABORT,'fixture'); END");
        CHECK_FALSE(db.update_local_playback_options({.shuffle_ = true}, 7, deadline));
        CHECK_FALSE(
            db.update_local_playback_options({.volume_ = std::numeric_limits<float>::quiet_NaN()}, 7, deadline));
        const auto old = db.load_local_queue();
        REQUIRE(old);
        CHECK(old->revision_ == 7);
        CHECK(old->options_ == availability->options_);
    }
}

TEST_CASE("DB-14 queue recovery preserves one committed snapshot and repairs only the current reference",
          "[database][local-queue][queue-recovery]")
{
    const std::string_view scenario{GENERATE("concurrent commit", "missing item", "wrong queue", "unrelated damage")};
    CAPTURE(scenario);
    const DatabaseDirectory directory;
    auto                    opened{data::DatabaseService::open(directory.data_directory())};
    REQUIRE(opened);
    auto&                    db{**opened};
    Probe                    sql{directory.database_path()};
    const domain::ProviderId owner{"toneferry.local-file"};
    const auto               makeAsset{[&] {
        const domain::LocalAssetId asset{domain::Uuid::random_v4()};
        REQUIRE(db.stage_local_asset(asset, owner, {directory.root() / "selected.flac", "Selected", "1", "2", 100, 0}));
        REQUIRE(db.change_local_asset(asset, owner, data::LocalAssetChange::Activate));
        return asset;
    }};
    const std::array         items{
        data::LocalQueueItem{domain::QueueItemId{domain::Uuid::random_v4()},
                             domain::TrackId{domain::Uuid::random_v4()}},
        data::LocalQueueItem{domain::QueueItemId{domain::Uuid::random_v4()},
                             domain::TrackId{domain::Uuid::random_v4()}}
    };
    const domain::SourceId currentSource{domain::Uuid::random_v4()};
    const auto             deadline{domain::SteadyTimePoint::clock::now() + std::chrono::seconds{5}};
    REQUIRE(db.insert_local_playback(items[0], makeAsset(), domain::SourceId{domain::Uuid::random_v4()}, owner, 0,
                                     deadline));
    REQUIRE(db.insert_local_playback(items[1], makeAsset(), currentSource, owner, 1, deadline));
    const data::LocalQueueCheckpoint checkpoint{
        currentSource,
        {.extent_ = domain::MediaExtent::FullTrack, .version_ = domain::MediaVersionId{domain::Uuid::random_v4()}},
        500
    };
    REQUIRE(db.save_local_queue_checkpoint(items[1], 2, checkpoint, deadline));
    sql.execute("UPDATE queue_state SET volume=0.75,muted=1,repeat_mode='all' WHERE queue_id='local'");

    if (scenario == "concurrent commit")
    {
        const auto reader{[&] {
            const SqliteAutoExtension capture{capture_file_connection};
            return data::DatabaseService::open(directory.data_directory());
        }()};
        auto*      connection{std::exchange(openedFileConnection, nullptr)};
        REQUIRE(reader);
        REQUIRE(connection);

        struct Interleave
        {
            sqlite3*           writer_;
            std::optional<int> committed_;
        } sync{sql.handle(), std::nullopt};

        /* en: Commit on the reader's first queue row, after SQLite has fixed that read snapshot.
         * zh_CN: 在读取首个队列行、SQLite 已固定读快照后提交另一连接。 */
        REQUIRE(sqlite3_trace_v2(
                    connection, SQLITE_TRACE_ROW,
                    [](unsigned, void* context, void* statement, void*) noexcept {
                        auto&       gate{*static_cast<Interleave*>(context)};
                        const auto* query{sqlite3_sql(static_cast<sqlite3_stmt*>(statement))};
                        if (!gate.committed_ && query &&
                            std::string_view{query}.contains("FROM queue_state q LEFT JOIN queue_items"))
                            gate.committed_ = sqlite3_exec(gate.writer_, "COMMIT", nullptr, nullptr, nullptr);
                        return 0;
                    },
                    &sync) == SQLITE_OK);
        sql.execute(
            "PRAGMA foreign_keys=ON; BEGIN IMMEDIATE; DELETE FROM queue_resume_checkpoint;"
            "UPDATE queue_items SET position=2-position WHERE position=0;"
            "UPDATE queue_items SET position=0 WHERE position=1;"
            "UPDATE queue_items SET position=1 WHERE position=2;"
            "UPDATE queue_state SET revision=3,current_item_id=(SELECT item_id FROM queue_items WHERE position=1)");
        const auto before{(*reader)->load_local_queue()};
        REQUIRE(sqlite3_trace_v2(connection, 0, nullptr, nullptr) == SQLITE_OK);
        REQUIRE(sync.committed_ == SQLITE_OK);
        REQUIRE(before);
        CHECK(before->revision_ == 2);
        CHECK(std::ranges::equal(before->items_, items));
        CHECK(before->current_ == items[1].id_);
        REQUIRE(before->checkpoint_);
        CHECK(before->checkpoint_->positionMs_ == checkpoint.positionMs_);
        CHECK(before->checkpoint_->source_ == checkpoint.source_);
        CHECK(before->checkpoint_->edition_ == checkpoint.edition_);
        const auto after{(*reader)->load_local_queue()};
        REQUIRE(after);
        CHECK(after->revision_ == 3);
        CHECK(std::ranges::equal(after->items_, items | std::views::reverse));
        CHECK(after->current_ == items[0].id_);
        CHECK_FALSE(after->checkpoint_);
        return;
    }

    opened->reset();
    sql.execute("PRAGMA foreign_keys=OFF; UPDATE queue_state SET "
                "current_item_id='00000000-0000-4000-8000-000000000000' WHERE queue_id='local'");
    if (scenario == "wrong queue")
    {
        sql.execute("DELETE FROM queue_resume_checkpoint;"
                    "INSERT INTO queue_state(queue_id,repeat_mode,shuffle,volume,muted,updated_at) "
                    "VALUES('other','off',0,1.0,0,0);"
                    "INSERT INTO queue_items(item_id,queue_id,track_id,origin,position,added_at) "
                    "SELECT q.current_item_id,'other',i.track_id,'local',0,0 FROM queue_state q JOIN queue_items i "
                    "ON i.queue_id=q.queue_id WHERE q.queue_id='local' AND i.position=0");
        CHECK(sql.scalar("SELECT count(*) FROM pragma_foreign_key_check") == "0");
    }
    if (scenario == "unrelated damage")
    {
        sql.execute("INSERT INTO track_artists VALUES ('missing',0,'artist',NULL)");
        const auto rejected{data::DatabaseService::open(directory.data_directory())};
        REQUIRE_FALSE(rejected);
        CHECK(rejected.error().code_ == domain::ErrorCode::IntegrityFailure);
        CHECK(sql.scalar("SELECT revision=2 AND current_item_id IS NOT NULL FROM queue_state") == "1");
        CHECK(sql.scalar("SELECT position_ms FROM queue_resume_checkpoint") == "500");
        return;
    }

    const auto repaired{data::DatabaseService::open(directory.data_directory())};
    REQUIRE(repaired);
    REQUIRE((*repaired)->health());
    const auto snapshot{(*repaired)->load_local_queue()};
    REQUIRE(snapshot);
    CHECK(snapshot->revision_ == 3);
    CHECK(std::ranges::equal(snapshot->items_, items));
    CHECK_FALSE(snapshot->current_);
    CHECK_FALSE(snapshot->checkpoint_);
    CHECK_FALSE(snapshot->selection_);
    CHECK(sql.scalar("SELECT count(*) FROM queue_resume_checkpoint") == "0");
    CHECK(sql.scalar("SELECT volume=0.75 AND muted=1 AND repeat_mode='all' FROM queue_state WHERE queue_id='local'") ==
          "1");
}

TEST_CASE("lyrics offset is scoped by track and survives reopening the database", "[database][lyrics]")
{
    DatabaseDirectory files;
    const auto        track{domain::TrackId{domain::Uuid::random_v4()}};
    const auto        other{domain::TrackId{domain::Uuid::random_v4()}};
    const auto        unknown{domain::TrackId{domain::Uuid::random_v4()}};
    {
        const auto service{data::DatabaseService::open(files.data_directory())};
        REQUIRE(service);
        Probe sql{files.database_path()};
        for (const auto& id : {track, other})
            sql.execute(std::format("INSERT INTO tracks(track_id,title,version_json,created_at,updated_at) "
                                    "VALUES ('{}','song','{{}}',0,0)",
                                    id.value().to_string())
                            .c_str());
        REQUIRE((*service)->load_lyrics_offset(track) == 0);
        const auto missing{(*service)->load_lyrics_offset(unknown)};
        REQUIRE_FALSE(missing);
        CHECK(missing.error().code_ == domain::ErrorCode::NotFound);
        const auto rejected{(*service)->set_lyrics_offset(unknown, 100)};
        REQUIRE_FALSE(rejected);
        CHECK(rejected.error().code_ == domain::ErrorCode::NotFound);
        REQUIRE((*service)->set_lyrics_offset(track, 10'000));
        CHECK((*service)->load_lyrics_offset(track) == 10'000);
        REQUIRE((*service)->set_lyrics_offset(track, -10'000));
        for (const auto invalid : {-10'001, 10'001})
        {
            const auto outOfRange{(*service)->set_lyrics_offset(track, invalid)};
            REQUIRE_FALSE(outOfRange);
            CHECK(outOfRange.error().code_ == domain::ErrorCode::InvalidArgument);
        }
        sql.execute("CREATE TRIGGER fail_offset BEFORE UPDATE ON lyrics_offsets "
                    "BEGIN SELECT RAISE(ABORT,'test failure'); END");
        const auto failed{(*service)->set_lyrics_offset(track, 200)};
        REQUIRE_FALSE(failed);
        CHECK(failed.error().code_ == domain::ErrorCode::StorageFailure);
        sql.execute("DROP TRIGGER fail_offset");
        CHECK((*service)->load_lyrics_offset(track) == -10'000);
        CHECK((*service)->load_lyrics_offset(other) == 0);
    }
    const auto reopened{data::DatabaseService::open(files.data_directory())};
    REQUIRE(reopened);
    CHECK((*reopened)->load_lyrics_offset(track) == -10'000);
    CHECK((*reopened)->load_lyrics_offset(other) == 0);
}

TEST_CASE("lyrics offset does not turn a failed database read into a zero default", "[database][lyrics]")
{
    DatabaseDirectory files;
    const auto        service{data::DatabaseService::open(files.data_directory())};
    REQUIRE(service);
    Probe sql{files.database_path()};
    sql.execute("DROP TABLE lyrics_offsets");
    const auto failed{(*service)->load_lyrics_offset(domain::TrackId{domain::Uuid::random_v4()})};
    REQUIRE_FALSE(failed);
    CHECK(failed.error().code_ == domain::ErrorCode::StorageFailure);
}

TEST_CASE("lyrics rollback command backs up and preserves the legacy audio grant", "[lyrics][database][backup]")
{
    DatabaseDirectory files;
    const auto        media{files.root() / "song.flac"};
    std::ofstream{media} << "audio";
    const domain::LocalAssetId asset{domain::Uuid::random_v4()};
    const domain::TrackId      track{domain::Uuid::random_v4()};
    const domain::ProviderId   owner{"toneferry.local-file"};
    const auto                 original{
        data::LocalAssetSelection{media, "Song", "1", "2", 5, 4, data::LocalLyricsIdentity{1, 3, 6, -5}}
    };
    {
        auto service{data::DatabaseService::open(files.data_directory())};
        REQUIRE(service);
        REQUIRE((*service)->stage_local_asset(asset, owner, original));
        REQUIRE((*service)->change_local_asset(asset, owner, data::LocalAssetChange::Activate));
        Probe sql{files.database_path()};
        sql.execute(std::format("INSERT INTO tracks(track_id,title,version_json,created_at,updated_at) "
                                "VALUES ('{}','song','{{}}',0,0)",
                                track.value().to_string())
                        .c_str());
        REQUIRE((*service)->set_lyrics_offset(track, -700));
        const auto lock{tone_ferry::platform::arch::InstanceLock::acquire(files.data_directory())};
        REQUIRE(lock);
        CHECK(run_database_maintenance(files.root(), {"prepare-lyrics-rollback"}) != 0);
        CHECK(sql.scalar("SELECT media_identity_json FROM local_assets") == R"({"lrc":[1,3,6,-5]})");
    }
    REQUIRE(run_database_maintenance(files.root(), {"prepare-lyrics-rollback"}) == 0);
    auto service{data::DatabaseService::open(files.data_directory())};
    REQUIRE(service);
    const auto loaded{(*service)->load_active_local_asset(asset, owner)};
    REQUIRE(loaded);
    CHECK_FALSE(loaded->lyrics_);
    CHECK(loaded->path_ == original.path_);
    CHECK(loaded->inode_ == original.inode_);
    CHECK((*service)->load_lyrics_offset(track) == -700);
    const auto backups{files.data_directory() / "backups"};
    const auto first{fs::directory_iterator{backups}};
    REQUIRE(first != fs::directory_iterator{});
    Probe backup{first->path()};
    CHECK(backup.scalar("SELECT media_identity_json FROM local_assets") == R"({"lrc":[1,3,6,-5]})");
    Probe live{files.database_path()};
    CHECK(live.scalar("SELECT media_identity_json FROM local_assets WHERE authorization_state='active'") == "{}");
    REQUIRE((*service)->prepare_lyrics_rollback());
    CHECK((*service)->load_active_local_asset(asset, owner));
}

TEST_CASE("Appearance settings share the font revision and survive reopening", "[database][settings]")
{
    DatabaseDirectory                   files;
    const domain::AppearancePreferences chosen{domain::AppearanceTheme::Dark, domain::ReducedMotion::On, true};
    {
        const auto db{data::DatabaseService::open(files.data_directory())};
        REQUIRE(db);
        const auto initial{(*db)->load_font_scale()};
        REQUIRE(initial);
        CHECK(initial->appearance_ == domain::AppearancePreferences{});
        CHECK(initial->appearance_.motion_ == domain::ReducedMotion::Off);
        const auto stored{(*db)->set_appearance(chosen, initial->revision_)};
        REQUIRE(stored);
        CHECK(stored->appearance_ == chosen);
        CHECK(stored->revision_ == 1);
        const auto stale{(*db)->set_font_scale(125, initial->revision_)};
        REQUIRE_FALSE(stale);
        CHECK(stale.error().code_ == domain::ErrorCode::Conflict);
        const auto scaled{(*db)->set_font_scale(150, stored->revision_)};
        REQUIRE(scaled);
        CHECK(scaled->appearance_ == chosen);
        Probe sql{files.database_path()};
        sql.execute("CREATE TRIGGER fail_motion BEFORE UPDATE ON settings WHEN NEW.key='appearance.reduceMotion' "
                    "BEGIN SELECT RAISE(ABORT,'test'); END");
        const auto failed{
            (*db)->set_appearance({domain::AppearanceTheme::Light, domain::ReducedMotion::Off}, scaled->revision_)};
        REQUIRE_FALSE(failed);
        CHECK(failed.error().code_ == domain::ErrorCode::StorageFailure);
        sql.execute("DROP TRIGGER fail_motion");
    }
    const auto reopened{data::DatabaseService::open(files.data_directory())};
    REQUIRE(reopened);
    const auto saved{(*reopened)->load_font_scale()};
    REQUIRE(saved);
    CHECK(saved->appearance_ == chosen);
    CHECK(saved->percent_ == 150);
    CHECK(saved->revision_ == 2);
    Probe sql{files.database_path()};
    sql.execute("UPDATE settings SET value_json='true' WHERE key='appearance.reduceMotion'");
    const auto invalid{(*reopened)->load_font_scale()};
    REQUIRE_FALSE(invalid);
    CHECK(invalid.error().messageKey_ == "settings.reduceMotion");
    sql.execute("DELETE FROM settings WHERE key='appearance.reduceMotion'");
    sql.execute("UPDATE settings SET value_json='1' WHERE key='appearance.accessibilityMode'");
    const auto malformed{(*reopened)->load_font_scale()};
    REQUIRE_FALSE(malformed);
    CHECK(malformed.error().messageKey_ == "settings.accessibilityMode");
    sql.execute("DELETE FROM settings WHERE key='appearance.accessibilityMode'");
    const auto legacy{(*reopened)->load_font_scale()};
    REQUIRE(legacy);
    CHECK_FALSE(legacy->appearance_.accessibilityMode_);
    CHECK(legacy->appearance_.motion_ == domain::ReducedMotion::Off);
}

TEST_CASE("Local storage health check reports invalid references without repairing them", "[database][diagnostics]")
{
    DatabaseDirectory files;
    auto              service{data::DatabaseService::open(files.data_directory())};
    REQUIRE(service);
    REQUIRE((*service)->health());
    Probe sqlite{files.database_path()};
    sqlite.execute("PRAGMA foreign_keys=OFF; INSERT INTO lyrics_offsets VALUES ('missing-track', 500, 0)");
    const auto result{(*service)->health()};
    REQUIRE_FALSE(result);
    CHECK(result.error().code_ == domain::ErrorCode::IntegrityFailure);
    CHECK(result.error().messageKey_ == "database.foreignKeyCheck");
    CHECK(result.error().safeDetails_.empty());
    CHECK(sqlite.scalar("SELECT count(*) FROM lyrics_offsets WHERE track_id='missing-track'") == "1");
}

TEST_CASE("Local storage health check interrupts a running scan without affecting the next operation",
          "[database][diagnostics]")
{
    using namespace std::chrono_literals;
    DatabaseDirectory files;
    const auto        service{[&] {
        const SqliteAutoExtension capture{capture_file_connection};
        return data::DatabaseService::open(files.data_directory());
    }()};
    auto*             connection{std::exchange(openedFileConnection, nullptr)};
    REQUIRE(service);
    REQUIRE(connection);
    Probe sqlite{files.database_path()};
    sqlite.execute("CREATE TABLE health_probe(value INTEGER NOT NULL CHECK (value > 0));"
                   "WITH RECURSIVE rows(x) AS (VALUES(1) UNION ALL SELECT x+1 FROM rows WHERE x < 8192)"
                   " INSERT INTO health_probe SELECT x FROM rows;");

    enum class Interrupt
    {
        None,
        Request,
        Worker,
        Deadline
    };
    const auto run_scan{[&](Interrupt interrupt) {
        std::stop_source               worker;
        const domain::OperationContext context{.operationId_ = domain::OperationId{domain::Uuid::random_v4()},
                                               .deadline_    = domain::SteadyTimePoint::clock::now() +
                                                               (interrupt == Interrupt::Deadline ? 1s : 5s),
                                               .cancellation_{},
                                               .retryBudget_{}};
        struct Scan
        {
            const domain::OperationContext& context_;
            std::stop_source&               worker_;
            Interrupt                       interrupt_;
            int                             steps_{};
        } scan{context, worker, interrupt};
        /* en: Interrupt after the SQLite statement starts, then compare its VM steps to the complete scan.
           zh_CN: 在 SQLite 语句开始执行后中断，并将已执行的虚拟机步数与完整扫描对比。 */
        REQUIRE(sqlite3_trace_v2(
                    connection, SQLITE_TRACE_STMT | SQLITE_TRACE_PROFILE,
                    [](unsigned event, void* userdata, void* statement, void*) noexcept {
                        auto&       scan{*static_cast<Scan*>(userdata)};
                        auto*       stmt{static_cast<sqlite3_stmt*>(statement)};
                        const auto* sql{sqlite3_sql(stmt)};
                        if (!sql || std::string_view{sql} != "PRAGMA main.quick_check")
                            return 0;
                        if (event == SQLITE_TRACE_PROFILE)
                            scan.steps_ = sqlite3_stmt_status(stmt, SQLITE_STMTSTATUS_VM_STEP, 0);
                        else if (scan.interrupt_ == Interrupt::Request)
                            scan.context_.cancellation_.cancel();
                        else if (scan.interrupt_ == Interrupt::Worker)
                            scan.worker_.request_stop();
                        else if (scan.interrupt_ == Interrupt::Deadline)
                            std::this_thread::sleep_until(scan.context_.deadline_);
                        return 0;
                    },
                    &scan) == SQLITE_OK);
        auto result{(*service)->health(context, worker.get_token())};
        REQUIRE(sqlite3_trace_v2(connection, 0, nullptr, nullptr) == SQLITE_OK);
        return std::tuple{std::move(result), scan.steps_, context.operationId_};
    }};
    const auto [baseline, fullSteps, baselineId]{run_scan(Interrupt::None)};
    REQUIRE(baseline);
    REQUIRE(fullSteps > 4000);
    const auto interrupt{GENERATE(Interrupt::Request, Interrupt::Worker, Interrupt::Deadline)};
    const auto [result, steps, operation]{run_scan(interrupt)};
    REQUIRE_FALSE(result);
    CHECK(result.error().code_ ==
          (interrupt == Interrupt::Deadline ? domain::ErrorCode::DeadlineExceeded : domain::ErrorCode::Cancelled));
    CHECK(result.error().operation_ == operation);
    CHECK(steps > 0);
    CHECK(steps < fullSteps);
    CHECK((*service)->health());
    CHECK(sqlite.scalar("SELECT count(*) FROM health_probe") == "8192");
}

TEST_CASE("Local storage health check observes the deadline while SQLite waits for a lock", "[database][diagnostics]")
{
    using namespace std::chrono_literals;
    DatabaseDirectory files;
    const auto        service{[&] {
        const SqliteAutoExtension capture{capture_file_connection};
        return data::DatabaseService::open(files.data_directory());
    }()};
    auto*             connection{std::exchange(openedFileConnection, nullptr)};
    REQUIRE(service);
    REQUIRE(connection);
    REQUIRE(sqlite3_exec(connection, "PRAGMA journal_mode=DELETE", nullptr, nullptr, nullptr) == SQLITE_OK);
    Probe writer{files.database_path()};
    writer.execute("BEGIN EXCLUSIVE");
    const auto                     started{domain::SteadyTimePoint::clock::now()};
    const domain::OperationContext context{.operationId_ = domain::OperationId{domain::Uuid::random_v4()},
                                           .deadline_    = started + 100ms,
                                           .cancellation_{},
                                           .retryBudget_{}};
    const auto                     result{(*service)->health(context, {})};
    const auto                     elapsed{domain::SteadyTimePoint::clock::now() - started};
    writer.execute("ROLLBACK");
    REQUIRE_FALSE(result);
    CHECK(result.error().code_ == domain::ErrorCode::DeadlineExceeded);
    CHECK(elapsed < 2s);
    int defaultTimeout{};
    REQUIRE(sqlite3_exec(
                connection, "PRAGMA busy_timeout",
                [](void* output, int, char** values, char**) noexcept -> int {
                    *static_cast<int*>(output) = std::atoi(values[0]);
                    return 0;
                },
                &defaultTimeout, nullptr) == SQLITE_OK);
    CHECK(defaultTimeout == 3000);
    CHECK((*service)->health());
}

TEST_CASE("RAL-RACE-05 deleted playback cannot advance its successor", "[database][local-queue]")
{
    const DatabaseDirectory directory;
    const auto              opened{data::DatabaseService::open(directory.data_directory())};
    REQUIRE(opened);
    auto&      db{**opened};
    Probe      sql{directory.database_path()};
    const auto track{domain::TrackId{domain::Uuid::random_v4()}};
    sql.execute(("INSERT INTO tracks(track_id,title,version_json,created_at,updated_at) VALUES ('" +
                 track.value().to_string() + "','Fixture','{}',0,0)")
                    .c_str());
    namespace app = tone_ferry::core::application;
    using tone_ferry::test::clock_at;
    const domain::QueueItemId a{domain::Uuid::random_v4()}, b{domain::Uuid::random_v4()}, c{domain::Uuid::random_v4()};
    const std::array          items{
        data::LocalQueueItem{a, track},
        data::LocalQueueItem{b, track},
        data::LocalQueueItem{c, track}
    };
    REQUIRE(db.replace_local_queue(items, a, 0) == 1);
    tone_ferry::test::VirtualClock time;
    app::PlayerService             player{[&] { return time.now(); }};
    const app::PlaybackSource      source{domain::SourceId{domain::Uuid::random_v4()}, true};
    player.set_queue({
        {{a, track, 1000, source}, false},
        {{b, track, 1000, source}, false},
        {{c, track, 1000, source}, false}
    });
    const auto start = [&] {
        const auto ctx{player.event_context()};
        REQUIRE(player.handle(app::BufferingStarted{ctx}));
        REQUIRE(player.handle(app::PlaybackStarted{ctx, time.now(), 0, source}));
        REQUIRE(player.snapshot().state_ == app::PlaybackState::Playing);
        return ctx;
    };
    REQUIRE(player.handle(app::LoadCommand{
        {a, track, 1000, source},
        true
    }));
    const auto old{start()};
    time.advance_by(std::chrono::seconds{1});
    const app::PlaybackClockUpdated tick{old, clock_at(old, time.now(), 0, 999)};
    const app::PlaybackEnded        eof{
        old, app::DrainedOutput{clock_at(old, time.now(), 0, 1000), 1000}
    };
    /* en: Mirror the session's commit callback. All rows share a track so only the queue identity distinguishes them.
       zh_CN: 按会话提交回调的顺序执行。三行共用曲目，只能通过队列项身份区分。 */
    const auto target{player.current_after_remove(a, a)};
    REQUIRE(target == b);
    const auto saved{
        db.edit_local_queue_selection(target, a, 1, domain::SteadyTimePoint::clock::now() + std::chrono::seconds{5})};
    REQUIRE(saved);
    REQUIRE(saved->current_ == b);
    REQUIRE(player.handle(app::RemoveQueueItemCommand{a}));
    REQUIRE(old.cancellation_.is_cancelled());
    const auto current{start()};
    const auto revision{player.snapshot().revision_};
    REQUIRE(player.handle(tick));
    CHECK(player.snapshot().revision_ == revision);
    REQUIRE(player.handle(eof));
    const auto after{player.snapshot()};
    CHECK(after.revision_ == revision);
    CHECK(after.currentItem_ == b);
    CHECK(after.session_ == current.session_);
    CHECK(after.state_ == app::PlaybackState::Playing);
    CHECK(player.natural_target() == c);
    const auto persisted{db.load_local_queue()};
    REQUIRE(persisted);
    CHECK(persisted->revision_ == 2);
    CHECK(persisted->current_ == b);
    REQUIRE(persisted->items_.size() == 2);
    CHECK(persisted->items_[0].id_ == b);
    CHECK(persisted->items_[1].id_ == c);
}
