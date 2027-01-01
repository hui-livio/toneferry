#include <array>
#include <windows.h>

#include <msiquery.h>

namespace
{

struct TableQueries
{
    const wchar_t* source;
    const wchar_t* clear;
    const wchar_t* target;
};

constexpr std::array kTables{
    TableQueries{L"SELECT * FROM TfEnglishLaunchCondition", L"DELETE FROM LaunchCondition",
                 L"SELECT * FROM LaunchCondition"                                                                       },
    TableQueries{L"SELECT * FROM TfEnglishActionText",      L"DELETE FROM ActionText",      L"SELECT * FROM ActionText" },
    TableQueries{L"SELECT * FROM TfEnglishError",           L"DELETE FROM Error",           L"SELECT * FROM Error"      },
    TableQueries{L"SELECT * FROM TfEnglishUIText",          L"DELETE FROM UIText",          L"SELECT * FROM UIText"     },
    TableQueries{L"SELECT * FROM TfEnglishDialog",          L"DELETE FROM Dialog",          L"SELECT * FROM Dialog"     },
    TableQueries{L"SELECT * FROM TfEnglishControl",         L"DELETE FROM Control",         L"SELECT * FROM Control"    },
    TableQueries{L"SELECT * FROM TfEnglishRadioButton",     L"DELETE FROM RadioButton",     L"SELECT * FROM RadioButton"},
};

bool select_english(MSIHANDLE db, const TableQueries& queries)
{
    PMSIHANDLE english, remove, active;
    if (MsiDatabaseOpenViewW(db, queries.source, &english) != ERROR_SUCCESS ||
        MsiDatabaseOpenViewW(db, queries.clear, &remove) != ERROR_SUCCESS ||
        MsiDatabaseOpenViewW(db, queries.target, &active) != ERROR_SUCCESS ||
        MsiViewExecute(english, 0) != ERROR_SUCCESS || MsiViewExecute(remove, 0) != ERROR_SUCCESS ||
        MsiViewExecute(active, 0) != ERROR_SUCCESS)
    {
        return false;
    }
    /* en: The active database is read-only. Only session-local records are permitted.
       zh_CN: 活动数据库为只读，仅允许插入当前会话内的临时记录。 */
    for (;;)
    {
        PMSIHANDLE row;
        const auto result{MsiViewFetch(english, &row)};
        if (result == ERROR_NO_MORE_ITEMS)
        {
            return true;
        }
        if (result != ERROR_SUCCESS || MsiViewModify(active, MSIMODIFY_INSERT_TEMPORARY, row) != ERROR_SUCCESS)
        {
            return false;
        }
    }
}

} /* namespace */

/**
 * en: Immediate MSI action. Borrow the current session and apply only the bundled
 * English UI rows. Fail the action if Windows Installer cannot load them.
 * zh_CN: MSI 即时操作。借用当前会话，仅加载包内的英文界面记录。加载失败时向安装器报告失败。
 */
extern "C" __declspec(dllexport) UINT __stdcall apply_english(MSIHANDLE session) noexcept
{
    /* en: The client and service have separate in-memory views. Never commit this change.
       zh_CN: 客户端和服务端各自持有内存视图，切勿提交此修改。 */
    PMSIHANDLE database{MsiGetActiveDatabase(session)};
    if (!database)
    {
        return ERROR_INSTALL_FAILURE;
    }
    for (const auto& queries : kTables)
    {
        if (!select_english(database, queries))
        {
            return ERROR_INSTALL_FAILURE;
        }
    }
    return ERROR_SUCCESS;
}
