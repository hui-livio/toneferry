export module ToneFerry.Core.Data;

import std;
import ToneFerry.Core.Domain;

export namespace tone_ferry::core::data
{

/**
 * en: Font scale in percent and the maximum revision across all settings (zero for an empty table).
 * zh_CN: 字体缩放百分比，以及所有设置的最大修订号（空表为零）。
 */
struct FontScaleSnapshot
{
    int          percent_{100};
    std::int64_t revision_{};
};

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
     * en: On the Database domain, copy committed WAL frames to the main file without waiting on readers.
     * A pinned reader or competing checkpointer returns Busy; an exhausted shutdown budget returns DeadlineExceeded.
     * zh_CN: 在 Database 域将已提交 WAL 帧写回主库，不等待读者。旧快照或并发检查点返回 Busy，关停预算用尽返回 DeadlineExceeded。
     */
    [[nodiscard]] domain::Result<void> checkpoint(domain::SteadyTimePoint deadline);

    /**
     * en: Reads one consistent snapshot on the Database domain; a missing key means 100%, not a write.
     * Malformed stored data or a failed read returns an error instead of a default snapshot.
     * zh_CN: 在 Database 执行域读取一致快照；缺键取 100%，不写回。数据格式错误或读取失败时返回错误而非默认快照。
     */
    [[nodiscard]] domain::Result<FontScaleSnapshot> load_font_scale() const;

    /**
     * en: On the Database domain, atomically stores 100..200 in steps of 25 and returns the committed snapshot.
     * Invalid input returns InvalidArgument; a stale aggregate revision returns Conflict. Other keys are preserved.
     * zh_CN: 在 Database 执行域原子保存 100 至 200、步长 25 的值并返回已提交快照。参数无效返回 InvalidArgument，
     * 聚合修订号过期返回 Conflict，保留其他键。
     */
    [[nodiscard]] domain::Result<FontScaleSnapshot> set_font_scale(int percent, std::int64_t expectedRevision);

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
