#include <catch2/catch_test_macros.hpp>
#include <sqlite3.h>

import std;
import ToneFerry.Core.Data;
import ToneFerry.Core.Domain;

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

class DenyMigrationRecord
{
public:
    DenyMigrationRecord()
    {
        REQUIRE(sqlite3_auto_extension(entry_point()) == SQLITE_OK);
    }
    ~DenyMigrationRecord()
    {
        sqlite3_cancel_auto_extension(entry_point());
    }
    DenyMigrationRecord(const DenyMigrationRecord&)            = delete;
    DenyMigrationRecord& operator=(const DenyMigrationRecord&) = delete;

private:
    static auto entry_point() -> void (*)()
    {
        return reinterpret_cast<void (*)()>(deny_migration_on_open);
    }
};
} /* namespace */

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
        const DenyMigrationRecord injection;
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
