module;

#include <cerrno>
#include <fcntl.h>
#include <linux/openat2.h>
#include <sys/stat.h>
#include <sys/syscall.h>
#include <unistd.h>

module ToneFerry.Platform.Arch.LocalFileHost;

import std;
import ToneFerry.Core.Audio;
import ToneFerry.Core.Data;
import ToneFerry.Core.Domain;
import ToneFerry.Core.Plugin;

namespace tone_ferry::platform::arch
{
namespace
{

namespace audio  = core::audio;
namespace data   = core::data;
namespace domain = core::domain;
namespace plugin = core::plugin;
using Context    = domain::OperationContext;
using Status     = domain::Result<void>;
using enum domain::ErrorCode;

std::unexpected<domain::ServiceError> fail(domain::ErrorCode code, const char* key, const Context& context)
{
    return std::unexpected(domain::ServiceError{.code_        = code,
                                                .messageKey_  = key,
                                                .provider_    = context.provider_,
                                                .operation_   = context.operationId_,
                                                .safeDetails_ = {}});
}

class FileDescriptor
{
public:
    explicit FileDescriptor(int number) noexcept : number_{number}
    {
    }
    FileDescriptor(FileDescriptor&& other) noexcept : number_{std::exchange(other.number_, -1)}
    {
    }
    FileDescriptor(const FileDescriptor&)            = delete;
    FileDescriptor& operator=(const FileDescriptor&) = delete;
    ~FileDescriptor()
    {
        if (number_ >= 0)
        {
            static_cast<void>(::close(number_));
        }
    }
    [[nodiscard]] int get() const noexcept
    {
        return number_;
    }

private:
    int number_;
};

Status check_active(const Context& context)
{
    return context.check_active(domain::SteadyTimePoint::clock::now());
}

std::unexpected<domain::ServiceError> open_error(int error, const Context& context)
{
    switch (error)
    {
    case ELOOP:
        return fail(Forbidden, "local_media.symlink_requires_selection", context);
    case ENOENT:
    case ENOTDIR:
        return fail(NotFound, "local_media.file_missing", context);
    case EACCES:
    case EPERM:
        return fail(Forbidden, "local_media.file_access_denied", context);
    case ENOSYS:
        return fail(Unsupported, "local_media.openat2_unavailable", context);
    default:
        return fail(StreamOpenFailed, "local_media.file_open_failed", context);
    }
}

domain::Result<plugin::LocalFileIdentity> file_identity(const FileDescriptor& fd, const Context& context)
{
    struct stat info{};
    if (::fstat(fd.get(), &info) != 0)
    {
        return fail(StreamOpenFailed, "local_media.file_stat_failed", context);
    }
    if (!S_ISREG(info.st_mode) || info.st_size < 0)
    {
        return fail(Unsupported, "local_media.regular_file_required", context);
    }
    constexpr std::int64_t kNanosPerSecond{1'000'000'000};
    const auto             seconds{info.st_mtim.tv_sec};
    const auto             nanos{info.st_mtim.tv_nsec};
    if (seconds < std::numeric_limits<std::int64_t>::min() / kNanosPerSecond ||
        seconds > (std::numeric_limits<std::int64_t>::max() - nanos) / kNanosPerSecond)
    {
        return fail(Unsupported, "local_media.file_timestamp_out_of_range", context);
    }
    return plugin::LocalFileIdentity{
        .deviceId_           = std::to_string(info.st_dev),
        .inode_              = std::to_string(info.st_ino),
        .size_               = static_cast<std::uint64_t>(info.st_size),
        .modifiedNs_         = seconds * kNanosPerSecond + nanos,
        .contentFingerprint_ = std::nullopt,
    };
}

struct OpenFile
{
    FileDescriptor            fd_;
    plugin::LocalFileIdentity identity_;
};

domain::Result<OpenFile> open_file(const std::filesystem::path& path, const Context& context,
                                   const plugin::LocalFileIdentity* expected = nullptr)
{
    if (auto active{check_active(context)}; !active)
    {
        return std::unexpected(std::move(active.error()));
    }
    if (!path.is_absolute() || path.native().contains('\0'))
    {
        return fail(InvalidArgument, "local_media.absolute_path_required", context);
    }
    const open_how       how{.flags = O_PATH | O_CLOEXEC, .mode = 0, .resolve = RESOLVE_NO_SYMLINKS};
    const FileDescriptor pinned{static_cast<int>(::syscall(SYS_openat2, AT_FDCWD, path.c_str(), &how, sizeof(how)))};
    if (pinned.get() < 0)
    {
        return open_error(errno, context);
    }
    const auto pinnedIdentity{file_identity(pinned, context)};
    if (!pinnedIdentity)
    {
        return std::unexpected(std::move(pinnedIdentity.error()));
    }
    if (expected && !plugin::matches_local_file_identity(*expected, *pinnedIdentity))
    {
        return fail(IntegrityFailure, "local_media.file_identity_changed", context);
    }
    /* 从已核验的普通文件描述符打开，避免路径替换后读到其他文件或设备。 */
    const auto     descriptorPath{"/proc/self/fd/" + std::to_string(pinned.get())};
    FileDescriptor fd{::open(descriptorPath.c_str(), O_RDONLY | O_CLOEXEC | O_NONBLOCK | O_NOCTTY)};
    if (fd.get() < 0)
    {
        return open_error(errno, context);
    }
    auto identity{file_identity(fd, context)};
    if (!identity)
    {
        return std::unexpected(std::move(identity.error()));
    }
    if (!plugin::matches_local_file_identity(*pinnedIdentity, *identity))
    {
        return fail(IntegrityFailure, "local_media.file_identity_changed", context);
    }
    if (auto active{check_active(context)}; !active)
    {
        return std::unexpected(std::move(active.error()));
    }
    return OpenFile{std::move(fd), std::move(*identity)};
}

class FileStream final : public audio::IByteStream
{
public:
    FileStream(FileDescriptor fd, off_t size, Context context)
        : fd_{std::move(fd)}, size_{size}, context_{std::move(context)}
    {
        context_.cancellation_ = context_.cancellation_.child();
    }

    [[nodiscard]] audio::StreamCapabilities capabilities() const noexcept override
    {
        return {.readable_ = true, .seekable_ = true, .finite_ = true, .size_ = static_cast<std::uint64_t>(size_)};
    }

    [[nodiscard]] Status cancel() override
    {
        context_.cancellation_.cancel();
        return {};
    }

    [[nodiscard]] domain::Result<audio::SeekResult> seek(audio::SeekTarget target) override
    {
        if (context_.cancellation_.is_cancelled())
        {
            return fail(Cancelled, "stream.cancelled", context_);
        }
        off_t base{};
        switch (target.origin_)
        {
        case audio::SeekOrigin::Begin:
            break;
        case audio::SeekOrigin::Current:
            base = position_;
            break;
        case audio::SeekOrigin::End:
            base = size_;
            break;
        default:
            return fail(InvalidArgument, "stream.invalid_seek", context_);
        }
        if (target.offset_ < -base || target.offset_ > size_ - base)
        {
            return fail(InvalidArgument, "stream.invalid_seek", context_);
        }
        position_ = base + target.offset_;
        return audio::SeekResult{.position_ = static_cast<std::uint64_t>(position_)};
    }

private:
    [[nodiscard]] domain::Result<audio::ReadResult> read_raw(std::span<std::byte> buffer) override
    {
        while (!context_.cancellation_.is_cancelled())
        {
            if (position_ == size_)
            {
                return audio::ReadResult{.status_ = audio::ReadStatus::EndOfStream};
            }
            if (buffer.empty())
            {
                return fail(InvalidArgument, "stream.empty_buffer", context_);
            }
            const auto count{std::min<std::uintmax_t>(
                {buffer.size(), static_cast<std::uintmax_t>(size_ - position_), std::numeric_limits<ssize_t>::max()})};
            /* shortcut: 读取前后检查取消，内核阻塞 I/O 的唤醒留到 S2 切歌中断验收。 */
            const auto read{::pread(fd_.get(), buffer.data(), count, position_)};
            const int  readError{errno};
            if (context_.cancellation_.is_cancelled())
            {
                break;
            }
            if (read < 0 && readError == EINTR)
            {
                continue;
            }
            if (read < 0)
            {
                return fail(StreamOpenFailed, "local_media.file_read_failed", context_);
            }
            if (read == 0)
            {
                return fail(IntegrityFailure, "local_media.file_truncated", context_);
            }
            position_ += read;
            return audio::ReadResult{.bytes_ = static_cast<std::size_t>(read), .status_ = audio::ReadStatus::Progress};
        }
        return fail(Cancelled, "stream.cancelled", context_);
    }

    FileDescriptor fd_;
    off_t          size_;
    Context        context_;
    off_t          position_{};
};

class LocalFileHost final : public plugin::LocalMediaHost
{
    struct Media
    {
        std::filesystem::path         path_;
        plugin::LocalFileIdentity     identity_;
        plugin::LocalMediaDescription description_;
    };

    enum class Authorization
    {
        Staged,
        Active,
        Revoked
    };
    struct Record
    {
        domain::ProviderId   owner_;
        std::optional<Media> media_;
        Authorization        state_{Authorization::Staged};
    };

public:
    explicit LocalFileHost(LocalAssetStore store = {}) : store_{std::move(store)}
    {
    }

private:
    LocalAssetStore                       store_;
    std::map<domain::Uuid::Bytes, Record> records_;
    std::mutex                            mutex_;

    /** Caller holds mutex_. */
    [[nodiscard]] domain::Result<Record*> find_owned(domain::LocalAssetId asset, const Context& context)
    {
        const auto entry{records_.find(asset.value().bytes())};
        if (entry == records_.end())
        {
            return fail(NotFound, "local_media.asset_not_found", context);
        }
        if (entry->second.owner_ != *context.provider_)
        {
            return fail(Forbidden, "local_media.asset_forbidden", context);
        }
        return &entry->second;
    }

    [[nodiscard]] domain::Result<Media> active_media(domain::LocalAssetId asset, const Context& context)
    {
        if (store_.load_)
        {
            return store_.load_(asset, *context.provider_, context).transform([&](data::LocalAssetSelection stored) {
                return Media{
                    std::move(stored.path_),
                    {std::move(stored.deviceId_), std::move(stored.inode_), stored.size_, stored.modifiedNs_,
                                          std::nullopt},
                    {.asset_       = asset,
                                          .displayName_ = std::move(stored.displayName_),
                                          .mediaType_   = {},
                                          .sizeBytes_   = stored.size_}
                };
            });
        }
        const std::scoped_lock lock{mutex_};
        const auto             record{find_owned(asset, context)};
        if (!record)
        {
            return std::unexpected(record.error());
        }
        if ((*record)->state_ != Authorization::Active)
        {
            return fail(Forbidden, "local_media.asset_not_active", context);
        }
        return *(*record)->media_;
    }

    [[nodiscard]] domain::Result<plugin::LocalMediaDescription>
    do_prepare_authorization(const plugin::LocalFileSelection& selection, const Context& context) override
    {
        auto file{open_file(selection.path_, context)};
        if (!file)
        {
            return std::unexpected(std::move(file.error()));
        }
        const domain::LocalAssetId    asset{domain::Uuid::random_v4()};
        plugin::LocalMediaDescription description{
            .asset_       = asset,
            .displayName_ = selection.displayName_,
            .mediaType_   = {},
            .sizeBytes_   = file->identity_.size_,
        };
        if (store_.stage_)
        {
            const auto& identity{file->identity_};
            return store_
                .stage_(asset, *context.provider_,
                        {selection.path_, selection.displayName_, identity.deviceId_, identity.inode_, identity.size_,
                         identity.modifiedNs_},
                        context)
                .transform([&] { return std::move(description); });
        }
        Record record{
            *context.provider_, Media{selection.path_, std::move(file->identity_), description}
        };
        const std::scoped_lock lock{mutex_};
        if (!records_.try_emplace(asset.value().bytes(), std::move(record)).second)
        {
            return fail(Conflict, "local_media.asset_exists", context);
        }
        return description;
    }

    [[nodiscard]] Status do_activate_authorization(domain::LocalAssetId asset, const Context& context) override
    {
        if (store_.change_)
        {
            if (auto active{check_active(context)}; !active)
                return active;
            return store_.change_(asset, *context.provider_, data::LocalAssetChange::Activate, context);
        }
        const std::scoped_lock lock{mutex_};
        const auto             record{find_owned(asset, context)};
        if (!record)
        {
            return std::unexpected(record.error());
        }
        if ((*record)->state_ != Authorization::Staged)
        {
            return fail(InvalidState, "local_media.asset_not_staged", context);
        }
        if (auto active{check_active(context)}; !active)
        {
            return active;
        }
        (*record)->state_ = Authorization::Active;
        return {};
    }

    [[nodiscard]] Status do_rollback_authorize(const plugin::LocalMediaDescription& description,
                                               const Context&                       context) override
    {
        if (store_.change_)
            return store_.change_(description.asset_, *context.provider_, data::LocalAssetChange::DiscardStaged,
                                  context);
        const std::scoped_lock lock{mutex_};
        const auto             record{find_owned(description.asset_, context)};
        if (!record)
        {
            return std::unexpected(record.error());
        }
        if ((*record)->state_ == Authorization::Staged)
        {
            records_.erase(description.asset_.value().bytes());
        }
        return {};
    }

    [[nodiscard]] Status do_check_authorization(domain::LocalAssetId asset, const Context& context) override
    {
        return do_describe(asset, context).transform([](const auto&) {});
    }

    [[nodiscard]] domain::Result<plugin::LocalMediaDescription> do_describe(domain::LocalAssetId asset,
                                                                            const Context&       context) override
    {
        auto media{active_media(asset, context)};
        if (!media)
        {
            return std::unexpected(std::move(media.error()));
        }
        return open_file(media->path_, context, &media->identity_).transform([&](OpenFile&&) {
            return std::move(media->description_);
        });
    }

    [[nodiscard]] domain::Result<ByteStream> do_open_stream(domain::LocalAssetId asset, const Context& context) override
    {
        const auto media{active_media(asset, context)};
        if (!media)
        {
            return std::unexpected(media.error());
        }
        return open_file(media->path_, context, &media->identity_).transform([&](OpenFile&& file) -> ByteStream {
            return std::make_unique<FileStream>(std::move(file.fd_), static_cast<off_t>(file.identity_.size_), context);
        });
    }

    [[nodiscard]] Status do_persist_revocation(domain::LocalAssetId asset, const Context& context) override
    {
        if (store_.change_)
            return store_.change_(asset, *context.provider_, data::LocalAssetChange::Revoke, context);
        const std::scoped_lock lock{mutex_};
        const auto             record{find_owned(asset, context)};
        if (!record)
        {
            return std::unexpected(record.error());
        }
        (*record)->state_ = Authorization::Revoked;
        return {};
    }

    [[nodiscard]] domain::Result<bool> do_is_revocation_persisted(domain::LocalAssetId asset,
                                                                  const Context&       context) override
    {
        if (store_.revoked_)
            return store_.revoked_(asset, *context.provider_, context);
        const std::scoped_lock lock{mutex_};
        return find_owned(asset, context).transform([](const Record* record) {
            return record->state_ == Authorization::Revoked;
        });
    }

    [[nodiscard]] Status do_cleanup_revoked_asset(domain::LocalAssetId asset, const Context& context) override
    {
        if (store_.change_)
            return store_.change_(asset, *context.provider_, data::LocalAssetChange::FinishRevocation, context);
        const std::scoped_lock lock{mutex_};
        const auto             record{find_owned(asset, context)};
        if (!record)
        {
            return std::unexpected(record.error());
        }
        if ((*record)->state_ != Authorization::Revoked)
        {
            return fail(InvalidState, "local_media.asset_not_revoked", context);
        }
        (*record)->media_.reset();
        return {};
    }
};

} /* namespace */

std::unique_ptr<core::plugin::LocalMediaHost> make_local_file_host()
{
    return std::make_unique<LocalFileHost>();
}

std::unique_ptr<core::plugin::LocalMediaHost> make_local_file_host(LocalAssetStore store)
{
    if (!store.stage_ || !store.load_ || !store.revoked_ || !store.change_)
        throw std::invalid_argument("LocalFileHost requires a complete persistent store");
    return std::make_unique<LocalFileHost>(std::move(store));
}

} /* namespace tone_ferry::platform::arch */
