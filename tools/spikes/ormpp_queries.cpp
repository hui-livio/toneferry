#include <concepts>
#include <coroutine>
#include <cstdlib>
#include <expected>
#include <filesystem>
#include <iostream>
#include <limits>
#include <memory>
#include <string>
#include <string_view>
#include <tuple>
#include <vector>

#include <ormpp/dbng.hpp>
#include <ormpp/sqlite.hpp>

namespace probe
{
struct Setting
{
    std::string key_;
    int         revision_{};
    bool operator==(const Setting&) const = default;
};

/* en: The upstream reflection macro declares unused parameters at the expansion site.
   zh_CN: 上游反射宏会在展开处声明未使用的参数。 */
#pragma GCC diagnostic push
#pragma GCC diagnostic ignored "-Wunused-parameter"
YLT_REFL(Setting, key_, revision_);
#pragma GCC diagnostic pop
} /* namespace probe */

namespace
{
using Database   = ormpp::dbng<ormpp::sqlite>;
using Projection = std::tuple<std::string, int>;
using probe::Setting;

struct ScratchDirectory
{
    std::filesystem::path path_;

    ~ScratchDirectory()
    {
        std::error_code ignored;
        std::filesystem::remove_all(path_, ignored);
    }
};

/**
 * en: Experimental synchronous backend for ormpp entity selection and tuple projections. Borrows one live
 * SQLite connection on its owner thread. Probe rows contain strings and int values. Each query returns
 * complete owned rows or an error with its operation and SQLite code. The connection outlives all builders.
 * zh_CN: 用于 ormpp 实体选择和元组投影的实验性同步后端。在所有者线程借用一个存活的 SQLite 连接。
 * 探针行仅含字符串和 int 值。每次查询返回完整的自有行或含操作阶段与 SQLite 错误码的失败。连接须比构建器长寿。
 */
class CheckedSqlite
{
public:
    struct QueryError
    {
        int              code_;
        std::string_view operation_;
    };

    static constexpr auto db_type_v{ormpp::DBType::sqlite};

    /** en: Borrows an open connection without changing its transaction or closing it.
     *  zh_CN: 借用已打开的连接，不改变其事务，也不关闭连接。 */
    explicit CheckedSqlite(sqlite3* connection) : connection_{connection}
    {
    }

    /** en: Satisfies dbng's teardown hook while leaving the borrowed connection with its owner.
     *  zh_CN: 满足 dbng 的析构回调契约，将借用连接留给其所有者。 */
    bool disconnect()
    {
        return true;
    }

    /** en: Builds entity reads with ormpp; the builder borrows this backend until collect returns.
     *  zh_CN: 使用 ormpp 构建实体读取；构建器借用此后端直至 collect 返回。 */
    auto select_all()
    {
        return ormpp::select_all(this);
    }

    /** en: Executes ormpp entity conditions or one explicit tuple projection using bound values.
     *  Rejects preparation, binding, stepping and decoding failures without publishing any rows.
     *  zh_CN: 以绑定值执行 ormpp 实体条件或一条显式元组投影。准备、绑定、执行和解码失败时不交付任何行。 */
    template <typename Row, typename... Args>
        requires((std::same_as<Args, int> || std::same_as<Args, std::string> || std::same_as<Args, std::string_view>) &&
                 ...)
    [[nodiscard]] std::expected<std::vector<Row>, QueryError> query_s(const std::string& condition, const Args&... args)
    {
        const auto    sql{[&] {
            if constexpr (iguana::ylt_refletable_v<Row>)
            {
                return ormpp::generate_query_sql<Row>(db_type_v, condition);
            }
            else
            {
                return condition;
            }
        }()};
        sqlite3_stmt* raw{};
        const char*   tail{};
        const auto    prepared{sqlite3_prepare_v2(connection_, sql.c_str(), -1, &raw, &tail)};
        const std::unique_ptr<sqlite3_stmt, decltype(&sqlite3_finalize)> statement{raw, sqlite3_finalize};
        if (prepared != SQLITE_OK)
        {
            return std::unexpected{
                QueryError{prepared, "prepare"}
            };
        }
        /* en: Reject empty SQL and additional statements before executing any part of the query.
           zh_CN: 在执行查询之前拒绝空 SQL 和附加语句。 */
        if (!raw || sql.find('\0') != std::string::npos ||
            std::string_view{tail}.find_first_not_of(" \t\r\n") != std::string_view::npos)
        {
            return std::unexpected{
                QueryError{SQLITE_MISUSE, "prepare"}
            };
        }
        if (!sqlite3_stmt_readonly(raw))
        {
            return std::unexpected{
                QueryError{SQLITE_READONLY, "prepare"}
            };
        }
        if (sqlite3_bind_parameter_count(raw) != sizeof...(Args))
        {
            return std::unexpected{
                QueryError{SQLITE_RANGE, "bind"}
            };
        }
        int                         binding{SQLITE_OK};
        int                         index{};
        [[maybe_unused]] const auto bind = [&](const auto& value) {
            ++index;
            if (binding == SQLITE_OK)
            {
                binding = bind_value(raw, index, value);
            }
        };
        (bind(args), ...);
        if (binding != SQLITE_OK)
        {
            return std::unexpected{
                QueryError{binding, "bind"}
            };
        }
        constexpr auto kColumns{[] {
            if constexpr (iguana::ylt_refletable_v<Row>)
            {
                return ylt::reflection::members_count_v<Row>;
            }
            else
            {
                return std::tuple_size_v<Row>;
            }
        }()};
        if (sqlite3_column_count(raw) != kColumns)
        {
            return std::unexpected{
                QueryError{SQLITE_MISMATCH, "decode"}
            };
        }
        /* en: Keep results local until SQLITE_DONE so a later failure cannot publish an earlier row.
           zh_CN: 收到 SQLITE_DONE 前将结果保留在本次调用内，避免后续失败交付已读的部分行。 */
        std::vector<Row> rows;
        for (auto code{sqlite3_step(raw)}; code != SQLITE_DONE; code = sqlite3_step(raw))
        {
            if (code != SQLITE_ROW)
            {
                return std::unexpected{
                    QueryError{code, "step"}
                };
            }
            Row        row{};
            int        column{};
            int        decoded{SQLITE_OK};
            const auto read = [&](auto& value) {
                if (decoded == SQLITE_OK)
                {
                    decoded = read_value(raw, column, value);
                }
                ++column;
            };
            if constexpr (iguana::ylt_refletable_v<Row>)
            {
                ylt::reflection::for_each(row, [&](auto& value, auto, auto) { read(value); });
            }
            else
            {
                std::apply([&](auto&... value) { (read(value), ...); }, row);
            }
            if (decoded != SQLITE_OK)
            {
                return std::unexpected{
                    QueryError{decoded, "decode"}
                };
            }
            rows.push_back(std::move(row));
        }
        return rows;
    }

private:
    static int bind_value(sqlite3_stmt* statement, int index, int value)
    {
        return sqlite3_bind_int(statement, index, value);
    }

    static int bind_value(sqlite3_stmt* statement, int index, std::string_view value)
    {
        return sqlite3_bind_text64(statement, index, value.empty() ? "" : value.data(), value.size(), SQLITE_TRANSIENT,
                                   SQLITE_UTF8);
    }

    static int read_value(sqlite3_stmt* statement, int column, int& value)
    {
        if (sqlite3_column_type(statement, column) != SQLITE_INTEGER)
        {
            return SQLITE_MISMATCH;
        }
        const auto integer{sqlite3_column_int64(statement, column)};
        if (integer < std::numeric_limits<int>::min() || integer > std::numeric_limits<int>::max())
        {
            return SQLITE_MISMATCH;
        }
        value = static_cast<int>(integer);
        return SQLITE_OK;
    }

    static int read_value(sqlite3_stmt* statement, int column, std::string& value)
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

    sqlite3* connection_;
};

template <typename Argument>
concept QueryArgument = requires(CheckedSqlite& reader, const std::string& sql, const Argument& argument) {
    reader.query_s<std::tuple<int>>(sql, argument);
};
static_assert(QueryArgument<int> && QueryArgument<std::string> && QueryArgument<std::string_view>);
static_assert(!QueryArgument<const char*> && !QueryArgument<std::nullptr_t>);

bool verify(const std::filesystem::path& file)
{
    const std::string key{"reader's ? setting"};
    Database          reader, writer;
    if (!reader.connect(file.string()) || !writer.connect(file.string()) ||
        reader.query_s<std::tuple<std::string>>("PRAGMA journal_mode=WAL") !=
            std::vector{std::tuple{std::string{"wal"}}} ||
        !writer.execute("CREATE TABLE Setting(key_ TEXT PRIMARY KEY, revision_ INTEGER NOT NULL)") ||
        !writer.execute("CREATE TABLE Marker(key_ TEXT NOT NULL)") ||
        !writer.execute("INSERT INTO Setting VALUES ('reader''s ? setting', 1)") ||
        !writer.execute("INSERT INTO Marker SELECT key_ FROM Setting"))
    {
        std::cerr << "Fixture setup failed\n";
        return false;
    }
    auto entity = [&](const std::string& bound, const auto&... extra) {
        using ormpp::col_info;
#pragma GCC diagnostic push
#pragma GCC diagnostic ignored "-Wmissing-field-initializers"
        return reader.select(ormpp::all).from<Setting>().where(col(&Setting::key_).param()).collect(bound, extra...);
#pragma GCC diagnostic pop
    };
    auto joined = [&](const std::string& bound) {
        return reader.query_s<Projection>(
            "SELECT s.key_, s.revision_ FROM Setting s JOIN Marker m ON s.key_=m.key_ WHERE m.key_=?", bound);
    };
    const std::vector<Setting> initial{
        Setting{key, 1}
    };
    if (!reader.begin() || entity(key) != initial || reader.has_error() || !entity("absent").empty() ||
        reader.has_error() || !joined("absent").empty() || reader.has_error() ||
        !writer.execute("UPDATE Setting SET revision_=2") ||
        joined(key) !=
            std::vector{
                Projection{key, 1}
    } ||
        reader.has_error() || !reader.commit() || joined(key) != std::vector{Projection{key, 2}} || reader.has_error())
    {
        std::cerr << "Bound entity/projection, miss or WAL snapshot mismatch\n";
        return false;
    }
    std::cout << "PASS bound reads, misses and WAL snapshot (SQLite " << sqlite3_libversion() << ")\n";

    /* en: Clear the candidate's sticky error before each fault so a previous failure cannot mask a silent one.
       zh_CN: 每次故障前清除候选库保留的错误标记，避免前一次失败掩盖静默错误。 */
    auto rejects = [&](const char* stage, auto query) {
        ormpp::sqlite::reset_error();
        const auto rows{query()};
        const bool rejected{rows.empty() && reader.has_error()};
        std::cout << (rejected ? "PASS " : "FAIL ") << stage << ": rows=" << rows.size()
                  << ", error=" << reader.has_error() << '\n';
        return rejected;
    };
    const auto prepare{
        rejects("prepare", [&] { return reader.query_s<std::tuple<int>>("SELECT missing FROM Setting"); })};
    const auto bind{rejects("extra binding", [&] { return reader.query_s<std::tuple<int>>("SELECT ?", 1, 2); })};
    const auto missingBind{rejects("missing binding", [&] { return reader.query_s<std::tuple<int>>("SELECT ?"); })};
    const auto entityBind{rejects("entity extra binding", [&] { return entity(key, 2); })};
    const auto step{rejects("step before first row",
                            [&] { return reader.query_s<std::tuple<int>>("SELECT abs(-9223372036854775808)"); })};
    const auto partial{rejects("step after first row", [&] {
        return reader.query_s<std::tuple<int>>("SELECT 1 UNION ALL SELECT abs(-9223372036854775808)");
    })};
    return prepare && bind && missingBind && entityBind && step && partial;
}

bool verify_adapter(const std::filesystem::path& file)
{
    Database writer;
    if (!writer.connect(file.string()) ||
        writer.query_s<std::tuple<std::string>>("PRAGMA journal_mode=WAL") !=
            std::vector{std::tuple{std::string{"wal"}}} ||
        !writer.execute("CREATE TABLE Setting(key_ TEXT PRIMARY KEY, revision_ INTEGER NOT NULL)") ||
        !writer.execute("CREATE TABLE Marker(key_ TEXT NOT NULL)") ||
        !writer.execute("INSERT INTO Setting VALUES ('reader''s ? setting', 1)") ||
        !writer.execute("INSERT INTO Marker SELECT key_ FROM Setting"))
    {
        std::cerr << "Adapter fixture setup failed\n";
        return false;
    }
    sqlite3*                                                 raw{};
    const auto                                               opened{sqlite3_open(file.c_str(), &raw)};
    const std::unique_ptr<sqlite3, decltype(&sqlite3_close)> connection{raw, sqlite3_close};
    if (opened != SQLITE_OK)
    {
        return false;
    }
    ormpp::dbng<CheckedSqlite> reader{raw};
    const std::string          key{"reader's ? setting"};
    auto                       entity = [&](const std::string& bound, const auto&... extra) {
        using ormpp::col_info;
#pragma GCC diagnostic push
#pragma GCC diagnostic ignored "-Wmissing-field-initializers"
        return reader.select(ormpp::all).from<Setting>().where(col(&Setting::key_).param()).collect(bound, extra...);
#pragma GCC diagnostic pop
    };
    auto joined = [&](const std::string& bound) {
        return reader.query_s<Projection>(
            "SELECT s.key_, s.revision_ FROM Setting s JOIN Marker m ON s.key_=m.key_ WHERE m.key_=?", bound);
    };
    const auto run = [&](const char* sql) { return sqlite3_exec(raw, sql, nullptr, nullptr, nullptr) == SQLITE_OK; };
    const std::vector<Setting> initial{
        Setting{key, 1}
    };
    const std::vector<Projection> before{
        Projection{key, 1}
    };
    const std::vector<Projection> after{
        Projection{key, 2}
    };
    if (!run("BEGIN") || entity(key) != initial || entity("absent") != std::vector<Setting>{} ||
        joined("absent") != std::vector<Projection>{} || !writer.execute("UPDATE Setting SET revision_=2") ||
        joined(key) != before || entity(key) != initial || !run("COMMIT") || joined(key) != after)
    {
        std::cerr << "Adapter bound reads, misses or WAL snapshot failed\n";
        return false;
    }
    std::cout << "PASS adapter bound reads, misses and WAL snapshot\n";
    const auto rejects = [&](std::string_view stage, int code, const auto& result) {
        const bool rejected{!result && result.error().code_ == code && result.error().operation_ == stage};
        std::cout << (rejected ? "PASS " : "FAIL ") << "adapter " << stage << " code=" << code << '\n';
        return rejected;
    };
    bool passed{true};
    passed &= rejects("prepare", SQLITE_ERROR, reader.query_s<std::tuple<int>>("SELECT missing FROM Setting"));
    passed &= rejects("bind", SQLITE_RANGE, reader.query_s<std::tuple<int>>("SELECT ?", 1, 2));
    passed &= rejects("bind", SQLITE_RANGE, reader.query_s<std::tuple<int>>("SELECT ?"));
    passed &= rejects("bind", SQLITE_RANGE, entity(key, 2));
    passed &= rejects("step", SQLITE_ERROR, reader.query_s<std::tuple<int>>("SELECT abs(-9223372036854775808)"));
    passed &= rejects("step", SQLITE_ERROR,
                      reader.query_s<std::tuple<int>>("SELECT 1 UNION ALL SELECT abs(-9223372036854775808)"));
    const auto previousLimit{sqlite3_limit(raw, SQLITE_LIMIT_LENGTH, 32)};
    passed &= rejects("bind", SQLITE_TOOBIG, reader.query_s<std::tuple<std::string>>("SELECT ?", std::string(64, 'x')));
    sqlite3_limit(raw, SQLITE_LIMIT_LENGTH, previousLimit);
    passed &= rejects("decode", SQLITE_MISMATCH, reader.query_s<std::tuple<int>>("SELECT NULL"));
    passed &= rejects("decode", SQLITE_MISMATCH, reader.query_s<std::tuple<int>>("SELECT 2147483648"));
    passed &= rejects("decode", SQLITE_MISMATCH, reader.query_s<std::tuple<int>>("SELECT 'bad'"));
    passed &= rejects("decode", SQLITE_MISMATCH, reader.query_s<std::tuple<int>>("SELECT 1, 2"));
    passed &= rejects("prepare", SQLITE_MISUSE, reader.query_s<std::tuple<int>>("SELECT 1; SELECT 2"));
    passed &= rejects("prepare", SQLITE_READONLY,
                      reader.query_s<std::tuple<int>>("UPDATE Setting SET revision_=3 RETURNING revision_"));
    passed &= rejects("decode", SQLITE_MISMATCH, reader.query_s<std::tuple<int>>("SELECT '7'"));
    passed &= rejects("decode", SQLITE_MISMATCH, reader.query_s<std::tuple<int>>("SELECT 7.0"));
    const std::vector<std::tuple<int>> integers{std::tuple{7}, std::tuple{42}};
    passed &= reader.query_s<std::tuple<int>>("SELECT ? UNION ALL SELECT ?", 7, 42) == integers;
    const std::string binaryText{"a\0b", 3};
    passed &= reader.query_s<std::tuple<std::string>>("SELECT ?", binaryText) == std::vector{std::tuple{binaryText}};
    passed &= reader.query_s<std::tuple<std::string>>("SELECT ?", std::string_view{}) ==
              std::vector{std::tuple{std::string{}}};
    passed &= joined(key) == after;
    passed &= sqlite3_next_stmt(raw, nullptr) == nullptr;
    if (!passed)
    {
        std::cerr << "Adapter error recovery, byte fidelity or statement cleanup failed\n";
    }
    return passed;
}
} /* namespace */

int main(int argc, char** argv)
{
    auto pattern{(std::filesystem::temp_directory_path() / "toneferry-ormpp-XXXXXX").string()};
    if (!::mkdtemp(pattern.data()))
    {
        std::cerr << "Cannot create private probe directory\n";
        return EXIT_FAILURE;
    }
    const ScratchDirectory scratch{pattern};
    if (argc == 2 && std::string_view{argv[1]} == "--upstream")
    {
        return verify(scratch.path_ / "probe.db") ? EXIT_SUCCESS : EXIT_FAILURE;
    }
    if (argc != 1)
    {
        std::cerr << "Usage: toneferry_ormpp_spike [--upstream]\n";
        return EXIT_FAILURE;
    }
    return verify_adapter(scratch.path_ / "probe.db") ? EXIT_SUCCESS : EXIT_FAILURE;
}
