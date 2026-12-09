export module ToneFerry.Platform.Arch.InstanceLock;

import std;
import ToneFerry.Core.Domain;

export namespace tone_ferry::platform::arch
{
/**
 * en: Exclusively owns a Linux flock for one ToneFerry data directory; transfer ownership via the unique pointer.
 * zh_CN: 独占一个 ToneFerry 数据目录的 Linux flock 锁；通过唯一指针转移所有权。
 */
class InstanceLock
{
public:
    /**
     * en: Acquire before opening storage. Supply an absolute private directory under trusted ancestors (which
     * may be symlinks). Creates missing paths; existing directory and lock must be owned by the effective user,
     * with modes 0700 and 0600 respectively. Independent callers may compete on any thread. Only contention
     * returns Busy; unsafe entries are not repaired. The caller must not replace the directory or lock entry.
     * zh_CN: 打开存储前调用。传入可信父路径（可含符号链接）下专属目录的绝对路径。缺失路径会创建；
     * 已有目录与锁文件须属于有效用户，权限分别为 0700 和 0600。独立调用方可从任意线程竞争，
     * 仅锁冲突返回 Busy；不修复不安全的已有项。调用方不得替换目录或锁文件。
     */
    [[nodiscard]] static core::domain::Result<std::unique_ptr<InstanceLock>>
    acquire(const std::filesystem::path& absoluteDataDirectory);

    /**
     * en: Close the descriptor without unlinking the file. A forked child must close inherited copies or exec.
     * zh_CN: 关闭描述符，不删除锁文件。fork 出的子进程须关闭继承的副本或执行 exec。
     */
    ~InstanceLock();
    InstanceLock(const InstanceLock&)            = delete;
    InstanceLock& operator=(const InstanceLock&) = delete;

private:
    explicit InstanceLock(int descriptor) noexcept;
    int descriptor_;
};
} /* namespace tone_ferry::platform::arch */
