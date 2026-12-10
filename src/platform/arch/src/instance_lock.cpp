module;

#include <cerrno>
#include <fcntl.h>
#include <sys/file.h>
#include <sys/stat.h>
#include <unistd.h>

module ToneFerry.Platform.Arch.InstanceLock;

import std;
import ToneFerry.Core.Domain;

namespace tone_ferry::platform::arch
{
namespace
{
namespace domain = core::domain;
using enum domain::ErrorCode;
constexpr mode_t kDirectoryMode{0700};
constexpr mode_t kFileMode{0600};
constexpr mode_t kModeMask{07777};
constexpr char   kLockName[]{"instance.lock"};

struct Descriptor
{
    explicit Descriptor(int fd) noexcept : fd_{fd}
    {
    }

    ~Descriptor()
    {
        if (fd_ >= 0)
        {
            ::close(fd_);
        }
    }

    Descriptor(const Descriptor&)            = delete;
    Descriptor& operator=(const Descriptor&) = delete;
    int fd_;
};

std::unexpected<domain::ServiceError> failure(domain::ErrorCode code, const char* key)
{
    return std::unexpected{
        domain::ServiceError{.code_ = code, .messageKey_ = key, .retryable_ = code == Busy, .safeDetails_ = {}}
    };
}

domain::Result<void> prepare_trusted_parents(const std::filesystem::path& parent)
{
    auto prefix{parent.root_path()};
    for (const auto& component : parent.relative_path())
    {
        prefix /= component;
        struct stat info{};
        if (::stat(prefix.c_str(), &info) == 0)
        {
            if (!S_ISDIR(info.st_mode))
            {
                return failure(StorageFailure, "instanceLock.createParent");
            }
            continue;
        }
        if (errno != ENOENT)
        {
            return failure(StorageFailure, "instanceLock.createParent");
        }
        if (::mkdir(prefix.c_str(), kDirectoryMode) != 0)
        {
            if (errno == EEXIST && ::stat(prefix.c_str(), &info) == 0 && S_ISDIR(info.st_mode))
            {
                continue;
            }
            return failure(StorageFailure, "instanceLock.createParent");
        }
        /* en: Restore search permission before descending; only a successful mkdir authorizes a mode change.
           zh_CN: 进入下一层前补齐遍历权限；仅在本次 mkdir 成功时才可修改权限。 */
        if (::fchmodat(AT_FDCWD, prefix.c_str(), kDirectoryMode, AT_SYMLINK_NOFOLLOW) != 0)
        {
            return failure(StorageFailure, "instanceLock.setParentMode");
        }
    }
    return {};
}

bool private_file(const struct stat& info)
{
    return S_ISREG(info.st_mode) && info.st_uid == ::geteuid() && info.st_nlink == 1 &&
           (info.st_mode & kModeMask) == kFileMode;
}
} /* namespace */

InstanceLock::InstanceLock(int descriptor) noexcept : descriptor_{descriptor}
{
}

InstanceLock::~InstanceLock()
{
    /* en: Closing, not unlocking or unlinking, preserves flock semantics across fork and keeps a stable lock inode.
       zh_CN: 仅关闭，不显式解锁或删除文件，保留跨 fork 的 flock 语义与稳定的锁文件 inode。 */
    ::close(descriptor_);
}

domain::Result<std::unique_ptr<InstanceLock>> InstanceLock::acquire(const std::filesystem::path& absoluteDataDirectory)
{
    const auto path{absoluteDataDirectory.has_filename() ? absoluteDataDirectory : absoluteDataDirectory.parent_path()};
    if (!path.is_absolute() || !path.has_filename() || path.filename() == "." || path.filename() == ".." ||
        path.native().contains('\0'))
    {
        return failure(InvalidArgument, "instanceLock.dataDirectory");
    }
    if (auto parents{prepare_trusted_parents(path.parent_path())}; !parents)
    {
        return std::unexpected{std::move(parents.error())};
    }
    const bool createdDirectory{::mkdir(path.c_str(), kDirectoryMode) == 0};
    if (!createdDirectory && errno != EEXIST)
    {
        return failure(StorageFailure, "instanceLock.createDirectory");
    }
    /* en: Ancestors are trusted, not the leaf. O_PATH pins the directory even if umask removed owner access.
       zh_CN: 信任父路径而非末级目录项。即使 umask 屏蔽了所有者访问权，O_PATH 仍可固定目录。 */
    Descriptor dir{::open(path.c_str(), O_PATH | O_DIRECTORY | O_NOFOLLOW | O_CLOEXEC)};
    if (dir.fd_ < 0)
    {
        return failure(errno == ENOTDIR || errno == ELOOP ? Forbidden : StorageFailure, "instanceLock.openDirectory");
    }
    if (createdDirectory && ::fchmodat(dir.fd_, "", kDirectoryMode, AT_EMPTY_PATH) != 0)
    {
        return failure(StorageFailure, "instanceLock.setDirectoryMode");
    }
    struct stat info{};
    if (::fstat(dir.fd_, &info) != 0)
    {
        return failure(StorageFailure, "instanceLock.statDirectory");
    }
    if (!S_ISDIR(info.st_mode) || info.st_uid != ::geteuid() || (info.st_mode & kModeMask) != kDirectoryMode)
    {
        return failure(Forbidden, "instanceLock.unsafeDirectory");
    }

    constexpr int kFlags{O_RDWR | O_NOFOLLOW | O_CLOEXEC | O_NONBLOCK | O_NOCTTY};
    Descriptor    file{::openat(dir.fd_, kLockName, kFlags | O_CREAT | O_EXCL, kFileMode)};
    if (file.fd_ >= 0)
    {
        /* en: Normalize only the exclusively created inode; never widen umask process-wide or repair existing files.
           zh_CN: 仅校正本次独占创建的 inode，不修改进程级 umask，也不修复已有文件。 */
        if (::fchmod(file.fd_, kFileMode) != 0)
        {
            return failure(StorageFailure, "instanceLock.setFileMode");
        }
    }
    else
    {
        if (errno != EEXIST)
        {
            return failure(StorageFailure, "instanceLock.createFile");
        }
        /* en: Reject special entries before open and validate the actual descriptor again before flock.
           zh_CN: 打开前拒绝特殊目录项；加锁前再次核验实际持有的描述符。 */
        if (::fstatat(dir.fd_, kLockName, &info, AT_SYMLINK_NOFOLLOW) != 0)
        {
            return failure(StorageFailure, "instanceLock.statFile");
        }
        if (!private_file(info))
        {
            return failure(Forbidden, "instanceLock.unsafeFile");
        }
        file.fd_ = ::openat(dir.fd_, kLockName, kFlags);
        if (file.fd_ < 0)
        {
            return failure(StorageFailure, "instanceLock.openFile");
        }
    }
    if (::fstat(file.fd_, &info) != 0)
    {
        return failure(StorageFailure, "instanceLock.statFile");
    }
    if (!private_file(info))
    {
        return failure(Forbidden, "instanceLock.unsafeFile");
    }
    while (::flock(file.fd_, LOCK_EX | LOCK_NB) != 0)
    {
        if (errno != EINTR)
        {
            return errno == EWOULDBLOCK ? failure(Busy, "instanceLock.busy")
                                        : failure(StorageFailure, "instanceLock.flock");
        }
    }
    return std::unique_ptr<InstanceLock>{new InstanceLock{std::exchange(file.fd_, -1)}};
}
} /* namespace tone_ferry::platform::arch */
