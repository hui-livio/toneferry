module;

#include <cerrno>
#include <fcntl.h>
#include <linux/fs.h>
#include <sys/stat.h>
#include <sys/syscall.h>
#include <unistd.h>

module ToneFerry.UI.Desktop.LocalProviderPackage;

import std;
import ToneFerry.Core.Domain;
import ToneFerry.Core.Plugin;
import ToneFerry.Core.Data;
import ToneFerry.Platform.QuickJS;

namespace tone_ferry::ui::desktop
{
namespace
{
namespace domain = core::domain;
namespace plugin = core::plugin;
namespace data   = core::data;
namespace fs     = std::filesystem;
using enum domain::ErrorCode;

std::unexpected<domain::ServiceError> error(domain::ErrorCode code, const char* message)
{
    return std::unexpected{
        domain::ServiceError{.code_ = code, .messageKey_ = message, .safeDetails_ = {}}
    };
}

struct File
{
    explicit File(const fs::path& path) : fd_{::open(path.c_str(), O_RDONLY | O_CLOEXEC | O_NOFOLLOW | O_NONBLOCK)}
    {
    }

    explicit File(int fd) : fd_{fd}
    {
    }

    File(File&& other) noexcept : fd_{std::exchange(other.fd_, -1)}
    {
    }

    ~File()
    {
        if (fd_ >= 0)
            ::close(fd_);
    }

    File(const File&)            = delete;
    File& operator=(const File&) = delete;
    int fd_;
};

struct VerifiedArchive
{
    std::vector<std::byte> bytes_;
    data::PluginVersion    version_;
};

domain::Result<VerifiedArchive> read_archive(const File&                                    source,
                                             const std::optional<plugin::Ed25519PublicKey>& publicKey)
{
    if (!publicKey)
        return error(Forbidden, "local_playback.local_provider_unconfigured");

    /* en: Check and read the same descriptor. A replaced path or a FIFO must not bypass the byte limit or block startup.
     * zh_CN: 在同一描述符上检查和读取，避免路径替换绕开大小上限或命名管道阻塞启动。 */
    struct stat info{};
    if (source.fd_ < 0 || ::fstat(source.fd_, &info) != 0 || !S_ISREG(info.st_mode))
        return error(StorageFailure, "plugin.package_unavailable");
    if (info.st_size <= 0 || std::cmp_greater(info.st_size, plugin::kOfficialPluginArchiveMaxBytes))
        return error(IntegrityFailure, "plugin.package_size_invalid");
    std::vector<std::byte> bytes(static_cast<std::size_t>(info.st_size));
    for (auto remaining{std::span{bytes}}; !remaining.empty();)
    {
        const auto count{::read(source.fd_, remaining.data(), remaining.size())};
        if (count < 0 && errno == EINTR)
            continue;
        if (count <= 0)
            return error(StorageFailure, "plugin.package_read_failed");
        remaining = remaining.subspan(static_cast<std::size_t>(count));
    }
    std::byte extra{};
    if (::read(source.fd_, &extra, 1) != 0)
        return error(IntegrityFailure, "plugin.package_size_changed");

    auto verified{plugin::verify_official_local_plugin(bytes, publicKey)};
    if (!verified)
        return std::unexpected{std::move(verified.error())};
    std::string digest{"sha256:"};
    for (const auto byte : verified->package_digest())
        std::format_to(std::back_inserter(digest), "{:02x}", byte);
    data::PluginVersion identity{.version_           = verified->manifest().version_,
                                 .packageDigest_     = std::move(digest),
                                 .signerKeyId_       = verified->manifest().signerKeyId_,
                                 .signerFingerprint_ = std::string{verified->signer_fingerprint()},
                                 .manifestJson_      = std::string{verified->manifest_json()}};
    auto plan{plugin::prepare_official_local_plugin(std::move(*verified), plugin::kOfficialLocalQuickJsVersion)};
    if (!plan)
        return std::unexpected{std::move(plan.error())};
    return VerifiedArchive{std::move(bytes), std::move(identity)};
}

domain::Result<VerifiedArchive> read_distribution(const fs::path&                                executableDirectory,
                                                  const std::optional<plugin::Ed25519PublicKey>& publicKey)
{
    if (!publicKey)
        return error(Forbidden, "local_playback.local_provider_unconfigured");
    if (!executableDirectory.is_absolute())
        return error(InvalidArgument, "plugin.package_directory_invalid");

    /* en: The distribution link selects exactly one version, never the newest directory or a user-supplied path.
     * zh_CN: 发行链接只指定一个版本，不从目录猜测最新版本，也不使用用户传入的路径。 */
    const auto      root{(executableDirectory / TONE_FERRY_PROVIDER_DIRECTORY).lexically_normal()};
    std::error_code ec;
    const auto      version{fs::read_symlink(root / "distributed", ec)};
    if (ec || !version.has_filename() || version.has_parent_path() || version == "." || version == ".." ||
        !fs::is_directory(fs::symlink_status(root / version, ec)))
        return error(StorageFailure, "plugin.package_version_unavailable");
    auto archive{read_archive(File{root / version / "local-provider.zip"}, publicKey)};
    if (!archive)
        return std::unexpected{std::move(archive.error())};
    if (archive->version_.version_ != version.native())
        return error(IntegrityFailure, "plugin.package_version_mismatch");
    return archive;
}

/* en: Walk only owned private directories relative to held descriptors. Never resolve a slot through a symlink.
 * zh_CN: 相对持有的描述符逐层打开当前用户的私有目录，版本槽不经过符号链接。 */
domain::Result<File> open_slot(const fs::path& directory, const std::string& version, bool create)
{
    if (version.empty() || version == "." || version == ".." || version.contains('/') || version.contains('\\') ||
        version.contains('\0'))
        return error(InvalidArgument, "plugin.slot_version_invalid");
    constexpr int kFlags{O_RDONLY | O_DIRECTORY | O_NOFOLLOW | O_CLOEXEC};
    File          parent{::open(directory.c_str(), kFlags)};
    for (const char* name : {"plugins", "toneferry.local-file", "versions", version.c_str()})
    {
        if (create && ::mkdirat(parent.fd_, name, 0700) < 0 && errno != EEXIST)
            return error(StorageFailure, "plugin.slot_create");
        File        child{::openat(parent.fd_, name, kFlags)};
        struct stat info{};
        if (child.fd_ < 0 || ::fstat(child.fd_, &info) != 0 || info.st_uid != ::geteuid() ||
            (info.st_mode & 0777) != 0700)
            return error(StorageFailure, "plugin.slot_directory");
        if (create && ::fsync(parent.fd_) < 0)
            return error(StorageFailure, "plugin.slot_sync");
        std::swap(parent.fd_, child.fd_);
    }
    return parent;
}

domain::Result<VerifiedArchive> read_slot(const fs::path& directory, const data::PluginVersion& expected,
                                          const plugin::Ed25519PublicKey& key)
{
    const auto slot{open_slot(directory, expected.version_, false)};
    if (!slot)
        return std::unexpected{slot.error()};
    const File file{::openat(slot->fd_, "provider.zip", O_RDONLY | O_CLOEXEC | O_NOFOLLOW | O_NONBLOCK)};
    auto       archive{read_archive(file, key)};
    if (!archive)
        return std::unexpected{std::move(archive.error())};
    if (archive->version_ != expected)
        return error(IntegrityFailure, "plugin.slot_identity_mismatch");
    return archive;
}

domain::Result<void> write_stage(int fd, std::span<const std::byte> remaining)
{
    while (!remaining.empty())
    {
        const auto count{::write(fd, remaining.data(), remaining.size())};
        if (count < 0 && errno == EINTR)
            continue;
        if (count <= 0)
            return error(StorageFailure, "plugin.slot_write");
        remaining = remaining.subspan(static_cast<std::size_t>(count));
    }
    if (::fsync(fd) < 0)
        return error(StorageFailure, "plugin.slot_sync");
    return {};
}

/* en: Some filesystems lack unnamed files or cannot publish them by descriptor. Only fall back for
 * unsupported operations, never mask failed writes, space exhaustion or a failed sync.
 * zh_CN: 部分文件系统不支持匿名文件或无法按描述符发布。仅在操作不受支持时回退，
 * 禁止掩盖写失败、空间不足和同步失败。 */
bool unsupported_anonymous_file(int reason)
{
    return reason == EOPNOTSUPP || reason == EINVAL || reason == EISDIR || reason == ENOENT || reason == EPERM ||
           reason == ENOSYS;
}

domain::Result<bool> publish_anonymous(int directory, std::span<const std::byte> bytes)
{
    /* en: Until publication the descriptor is the only reference. Process death releases partial bytes,
     * so recovery never has to guess ownership from a filename.
     * zh_CN: 发布前只有描述符持有该文件，进程退出会自动释放未写完的数据，恢复时无需从文件名推测归属。 */
    const File output{::openat(directory, ".", O_WRONLY | O_TMPFILE | O_CLOEXEC, 0600)};
    if (output.fd_ < 0)
    {
        if (unsupported_anonymous_file(errno))
            return false;
        return error(StorageFailure, "plugin.slot_stage");
    }
    if (auto saved{write_stage(output.fd_, bytes)}; !saved)
        return std::unexpected{std::move(saved.error())};
    if (::linkat(output.fd_, "", directory, "provider.zip", AT_EMPTY_PATH) == 0 || errno == EEXIST)
        return true;
    if (unsupported_anonymous_file(errno))
        return false;
    return error(StorageFailure, "plugin.slot_publish");
}

domain::Result<void> publish_named(int directory, std::span<const std::byte> bytes)
{
    const auto temporary{".stage-" + domain::Uuid::random_v4().to_string()};
    const File output{
        ::openat(directory, temporary.c_str(), O_WRONLY | O_CLOEXEC | O_CREAT | O_EXCL | O_NOFOLLOW, 0600)};
    if (output.fd_ < 0)
        return error(StorageFailure, "plugin.slot_stage");

    /* en: Under the instance lock, clean only this invocation's exclusive file. A stale name, link or
     * replacement must not authorize deletion, even if it looks exactly like a prior stage.
     * zh_CN: 持实例锁时仅清理本次独占创建的文件。即使名称相似，也不能据此删除遗留文件、链接或替换项。 */
    struct Cleanup
    {
        int         directory_;
        int         file_;
        const char* name_;

        bool owns_entry() const
        {
            struct stat held{}, named{};
            return name_ && ::fstat(file_, &held) == 0 &&
                   ::fstatat(directory_, name_, &named, AT_SYMLINK_NOFOLLOW) == 0 && S_ISREG(named.st_mode) &&
                   named.st_nlink == 1 && named.st_dev == held.st_dev && named.st_ino == held.st_ino;
        }

        ~Cleanup()
        {
            if (owns_entry())
                ::unlinkat(directory_, name_, 0);
        }
    } cleanup{directory, output.fd_, temporary.c_str()};

    if (auto saved{write_stage(output.fd_, bytes)}; !saved)
        return saved;
    if (!cleanup.owns_entry())
        return error(StorageFailure, "plugin.slot_stage");
    if (::syscall(SYS_renameat2, directory, temporary.c_str(), directory, "provider.zip", RENAME_NOREPLACE) == 0)
        cleanup.name_ = nullptr;
    else if (errno != EEXIST)
        return error(StorageFailure, "plugin.slot_publish");
    return {};
}

domain::Result<void> stage_slot(const fs::path& directory, const VerifiedArchive& archive,
                                const plugin::Ed25519PublicKey& key)
{
    auto slot{open_slot(directory, archive.version_.version_, true)};
    if (!slot)
        return std::unexpected{slot.error()};
    const auto published{publish_anonymous(slot->fd_, archive.bytes_)};
    if (!published)
        return std::unexpected{published.error()};
    if (!*published)
        if (auto fallback{publish_named(slot->fd_, archive.bytes_)}; !fallback)
            return fallback;

    /* en: Publication never replaces a version. Reuse an interrupted install's complete file only after
     * durable directory sync and verification of its signed identity against the candidate.
     * zh_CN: 发布不覆盖已有版本。目录同步且签名身份与候选一致后，才可复用安装中断时留下的完整文件。 */
    if (::fsync(slot->fd_) < 0)
        return error(StorageFailure, "plugin.slot_sync");
    return read_slot(directory, archive.version_, key).transform([](auto&&) {});
}

domain::Result<void> preflight(const fs::path& executableDirectory, const VerifiedArchive& archive,
                               const plugin::Ed25519PublicKey& key)
{
    const auto operation = [] {
        return domain::OperationContext{.operationId_ = domain::OperationId{domain::Uuid::random_v4()},
                                        .deadline_    = domain::SteadyTimePoint::clock::now() + std::chrono::seconds{5},
                                        .cancellation_{},
                                        .retryBudget_{}};
    };
    auto session{platform::quickjs::LocalProviderSession::start(
        executableDirectory / "toneferry_quickjs_startup_worker", archive.bytes_, key, operation())};
    if (!session)
        return std::unexpected{std::move(session.error())};
    return (*session)->shutdown(operation());
}

LocalProviderLoader loader_for(const fs::path& directory, data::PluginVersion version, plugin::Ed25519PublicKey key)
{
    return [directory, version = std::move(version), key] {
        return read_slot(directory, version, key).transform([](VerifiedArchive&& archive) {
            return std::move(archive.bytes_);
        });
    };
}
} /* namespace */

domain::Result<LocalProviderArchive>
read_signed_provider_archive(const fs::path& file, const std::optional<plugin::Ed25519PublicKey>& publicKey)
{
    return read_archive(File{file}, publicKey).transform([](VerifiedArchive&& archive) {
        return LocalProviderArchive{std::move(archive.bytes_), std::move(archive.version_.version_)};
    });
}

domain::Result<std::vector<std::byte>>
read_local_provider_package(const fs::path&                                executableDirectory,
                            const std::optional<plugin::Ed25519PublicKey>& publicKey)
{
    return read_distribution(executableDirectory, publicKey).transform([](VerifiedArchive&& archive) {
        return std::move(archive.bytes_);
    });
}

domain::Result<LocalProviderLoader> select_local_provider(const fs::path& executableDirectory,
                                                          const fs::path& dataDirectory,
                                                          const std::optional<plugin::Ed25519PublicKey>& publicKey,
                                                          ProviderMaintenance                            action)
{
    if (!publicKey)
        return error(Forbidden, "local_playback.local_provider_unconfigured");
    if (!executableDirectory.is_absolute() || !dataDirectory.is_absolute())
        return error(InvalidArgument, "plugin.package_directory_invalid");
    const domain::PluginId id{std::string{plugin::kOfficialLocalPluginId}};
    auto                   db{data::DatabaseService::open(dataDirectory)};
    if (!db)
        return std::unexpected{std::move(db.error())};
    const auto activation{(*db)->load_plugin_activation(id)};
    if (!activation)
        return std::unexpected{activation.error()};
    data::PluginSlots slots;
    if (*activation)
    {
        auto stored{(*db)->load_plugin_slots(id, *publicKey)};
        if (!stored)
            return std::unexpected{std::move(stored.error())};
        slots = std::move(*stored);
    }

    /* en: The committed pair is authoritative. A system update or a leftover staged file cannot undo a rollback.
     * zh_CN: 已提交双槽是唯一选择依据，系统升级或遗留暂存文件都不能撤销回滚。 */
    if (action == ProviderMaintenance::Startup && slots.active_)
        return loader_for(dataDirectory, *slots.active_, *publicKey);
    /* en: Legacy disabled profiles may have only an activation row. Defer all archive access to explicit
     * enable. The first enabled restart or explicit maintenance can then commit the initial slot.
     * zh_CN: 旧版停用配置可能仅有启停记录。显式启用前不读包，首次启用后重启或显式维护时再提交首槽。 */
    if (action == ProviderMaintenance::Startup && *activation && !(**activation).enabled_)
        return LocalProviderLoader{
            [executableDirectory, publicKey] { return read_local_provider_package(executableDirectory, publicKey); }};
    const bool rollback{action == ProviderMaintenance::Rollback};
    if (rollback && !slots.previous_)
        return error(NotFound, "plugin.slot_no_previous");
    auto candidate{rollback ? read_slot(dataDirectory, *slots.previous_, *publicKey)
                            : read_distribution(executableDirectory, publicKey)};
    if (!candidate)
        return std::unexpected{std::move(candidate.error())};
    if (slots.active_ && slots.active_->version_ == candidate->version_.version_ &&
        *slots.active_ != candidate->version_)
        return error(Conflict, "plugin.slot_version_conflict");

    /* en: Run no JS inside the switch transaction. Disabled installs retain their intent and never start a Worker.
     * zh_CN: 切换事务内不执行 JS。停用时保留原意图且不启动 Worker。 */
    if (!*activation || (**activation).enabled_)
        if (auto checked{preflight(executableDirectory, *candidate, *publicKey)}; !checked)
            return std::unexpected{std::move(checked.error())};
    if (!rollback)
        if (auto staged{stage_slot(dataDirectory, *candidate, *publicKey)}; !staged)
            return std::unexpected{std::move(staged.error())};
    const auto binding{*activation ? data::PluginBinding::Existing : data::PluginBinding::FirstInstall};
    if (auto saved{(*db)->switch_plugin_version(id, *publicKey, slots, candidate->version_, binding)}; !saved)
        return std::unexpected{std::move(saved.error())};
    return loader_for(dataDirectory, std::move(candidate->version_), *publicKey);
}
} /* namespace tone_ferry::ui::desktop */
