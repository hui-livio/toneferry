#include <cstdlib>
#include <iostream>
#include <memory>
#include <sqlite3.h>

int main()
{
    sqlite3*                                                 rawDatabase = nullptr;
    const int                                                opened      = sqlite3_open(":memory:", &rawDatabase);
    const std::unique_ptr<sqlite3, decltype(&sqlite3_close)> database{rawDatabase, sqlite3_close};
    if (opened != SQLITE_OK)
    {
        std::cerr << "Cannot open in-memory SQLite database: " << sqlite3_errstr(opened) << '\n';
        return EXIT_FAILURE;
    }

    constexpr auto kTransactions = "CREATE TABLE probe(value INTEGER NOT NULL);"
                                   "BEGIN; INSERT INTO probe VALUES (42); COMMIT;"
                                   "BEGIN; INSERT INTO probe VALUES (99); ROLLBACK;";
    if (sqlite3_exec(database.get(), kTransactions, nullptr, nullptr, nullptr) != SQLITE_OK)
    {
        std::cerr << "SQLite transaction failed: " << sqlite3_errmsg(database.get()) << '\n';
        return EXIT_FAILURE;
    }

    sqlite3_stmt* rawQuery = nullptr;
    const int     prepared = sqlite3_prepare_v2(database.get(), "SELECT value FROM probe", -1, &rawQuery, nullptr);
    const std::unique_ptr<sqlite3_stmt, decltype(&sqlite3_finalize)> query{rawQuery, sqlite3_finalize};
    if (prepared != SQLITE_OK || sqlite3_step(query.get()) != SQLITE_ROW || sqlite3_column_int(query.get(), 0) != 42 ||
        sqlite3_step(query.get()) != SQLITE_DONE)
    {
        std::cerr << "SQLite did not return exactly the committed row\n";
        return EXIT_FAILURE;
    }

    std::cout << "SQLite runtime " << sqlite3_libversion() << " (headers " << SQLITE_VERSION
              << "): in-memory commit and rollback verified\n";
    return EXIT_SUCCESS;
}
