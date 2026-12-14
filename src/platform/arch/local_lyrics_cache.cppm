export module ToneFerry.Platform.Arch.LocalLyricsCache;

import std;
import ToneFerry.Core.Plugin;

export namespace tone_ferry::platform::arch
{
/** en: Plugin-domain cache for one local Provider session. Holds at most 32 entries and 2 MiB of text in
 * sealed anonymous files. It has no path, disk index or authority to open an asset. Not thread-safe.
 * zh_CN: 单个本地音源会话的 Plugin 域缓存，最多以匿名封印文件保存 32 项、2 MiB 正文。
 * 没有路径、磁盘索引或开资产权限；不支持跨线程并发。 */
class LocalLyricsCache
{
public:
    /** en: Start empty, without opening any files.
     * zh_CN: 初始为空，不打开文件。 */
    LocalLyricsCache();

    /** en: Close all anonymous files; no cache survives destruction.
     * zh_CN: 关闭所有匿名文件，析构后无缓存留存。 */
    ~LocalLyricsCache();

    LocalLyricsCache(const LocalLyricsCache&)            = delete;
    LocalLyricsCache& operator=(const LocalLyricsCache&) = delete;

    /** en: Look up an already authorized key, returning owned text and updating recency. File read failure is a miss.
     * zh_CN: 查询已经验权的键，返回自有正文并更新使用顺序。读文件失败视为未命中。 */
    [[nodiscard]] std::optional<std::string> find(const core::plugin::LocalMediaHost::LyricsCacheKey& key);

    /** en: Best-effort insert of already validated, nonempty text up to 256 KiB. Borrows inputs during the call;
     * evicts least recently used entries. File/sealing failure leaves the caller free to use the original text.
     * zh_CN: 尽力存入已校验、非空且不超过 256 KiB 的正文，只在调用期间借用输入，按最近最少使用淘汰。
     * 文件操作或封印失败不妨碍调用方使用原始正文。 */
    void remember(const core::plugin::LocalMediaHost::LyricsCacheKey& key, std::string_view text) noexcept;

    /** en: Release all bodies for a disabled or closing Provider.
     * zh_CN: 音源停用或关停时释放全部正文。 */
    void clear() noexcept;

private:
    struct Impl;
    std::unique_ptr<Impl> impl_;
};
} /* namespace tone_ferry::platform::arch */
