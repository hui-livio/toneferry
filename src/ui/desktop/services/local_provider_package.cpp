module;

#include <cerrno>
#include <fcntl.h>
#include <sys/stat.h>
#include <unistd.h>

module ToneFerry.UI.Desktop.LocalProviderPackage;

import std;
import ToneFerry.Core.Domain;
import ToneFerry.Core.Plugin;

namespace tone_ferry::ui::desktop
{
namespace
{
namespace domain = core::domain;
namespace plugin = core::plugin;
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

    ~File()
    {
        if (fd_ >= 0)
            ::close(fd_);
    }

    File(const File&)            = delete;
    File& operator=(const File&) = delete;
    int fd_;
};

} /* namespace */

domain::Result<LocalProviderArchive>
read_signed_provider_archive(const fs::path& file, const std::optional<plugin::Ed25519PublicKey>& publicKey)
{
    if (!publicKey)
        return error(Forbidden, "local_playback.local_provider_unconfigured");

    /* en: Check and read the same descriptor. A replaced path or a FIFO must not bypass the byte limit or block startup.
     * zh_CN: 在同一描述符上检查和读取，避免路径替换绕开大小上限或命名管道阻塞启动。 */
    const File  source{file};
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
    auto plan{plugin::prepare_official_local_plugin(std::move(*verified), plugin::kOfficialLocalQuickJsVersion)};
    if (!plan)
        return std::unexpected{std::move(plan.error())};
    return LocalProviderArchive{std::move(bytes), plan->manifest().version_};
}

domain::Result<std::vector<std::byte>>
read_local_provider_package(const fs::path&                                executableDirectory,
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
    auto archive{read_signed_provider_archive(root / version / "local-provider.zip", publicKey)};
    if (!archive)
        return std::unexpected{std::move(archive.error())};
    if (archive->version_ != version.native())
        return error(IntegrityFailure, "plugin.package_version_mismatch");
    return std::move(archive->bytes_);
}

} /* namespace tone_ferry::ui::desktop */
