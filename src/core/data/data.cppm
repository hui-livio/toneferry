export module ToneFerry.Core.Data;

import std;
import ToneFerry.Core.Domain;

export namespace tone_ferry::core::data
{

/**
 * en: Owns one SQLite connection. Construct, use and destroy it on the serial Database execution domain.
 * zh_CN: 独占一个 SQLite 连接。须在串行 Database 执行域内创建、使用和销毁。
 */
class DatabaseService
{
public:
    /**
     * en: Opens toneferry.db in the absolute ToneFerry data directory resolved by the caller. The caller
     * holds the application instance lock and supplies trusted parent directories. Missing paths are created.
     * Existing objects must have private permissions. Startup failures return a structured error and leave
     * existing data in place. The returned pointer exclusively owns the service.
     * zh_CN: 在调用方解析的 ToneFerry 绝对数据目录中打开 toneferry.db。调用方持有应用实例锁，并提供可信父目录。
     * 缺失的路径会创建，已有对象须具有私有权限。启动失败时返回结构化错误并保留原有数据。返回指针独占服务。
     */
    [[nodiscard]] static domain::Result<std::unique_ptr<DatabaseService>>
    open(const std::filesystem::path& dataDirectory);

    /**
     * en: Checks consistency and foreign keys. Returns an error on corruption or an unreadable database.
     * zh_CN: 检查数据库一致性与外键。数据库损坏或不可读时返回错误。
     */
    [[nodiscard]] domain::Result<void> health() const;

    /**
     * en: Releases the owned connection on the Database execution domain.
     * zh_CN: 在 Database 执行域上释放独占连接。
     */
    ~DatabaseService();
    DatabaseService(const DatabaseService&)            = delete;
    DatabaseService& operator=(const DatabaseService&) = delete;

private:
    struct Impl;
    explicit DatabaseService(std::unique_ptr<Impl> impl);
    std::unique_ptr<Impl> impl_;
};

} /* namespace tone_ferry::core::data */
