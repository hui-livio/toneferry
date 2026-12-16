module;

#include <cerrno>
#include <fcntl.h>
#include <linux/memfd.h>
#include <linux/openat2.h>
#include <sodium.h>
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

domain::Result<plugin::LocalFileIdentity> file_identity(const FileDescriptor& fd, const Context& context,
                                                        timespec* changedAt = nullptr)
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
    if (changedAt)
        *changedAt = info.st_ctim;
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
    timespec                  changedAt_{};
};

std::string lyrics_revision(const OpenFile& file)
{
    const auto& revision{file.identity_};
    /* en: ctime also changes when an in-place edit preserves the size and restores the saved mtime.
       zh_CN: 原地编辑即使保持大小并恢复原 mtime，ctime 也会变化。 */
    return std::format("{}:{}:{}:{}:{}:{}", revision.deviceId_, revision.inode_, revision.size_, revision.modifiedNs_,
                       file.changedAt_.tv_sec, file.changedAt_.tv_nsec);
}

domain::Result<OpenFile> pin_file(const std::filesystem::path& path, const Context& context)
{
    if (auto active{check_active(context)}; !active)
    {
        return std::unexpected(std::move(active.error()));
    }
    if (!path.is_absolute() || path.native().contains('\0'))
    {
        return fail(InvalidArgument, "local_media.absolute_path_required", context);
    }
    const open_how how{.flags = O_PATH | O_CLOEXEC, .mode = 0, .resolve = RESOLVE_NO_SYMLINKS};
    FileDescriptor pinned{static_cast<int>(::syscall(SYS_openat2, AT_FDCWD, path.c_str(), &how, sizeof(how)))};
    if (pinned.get() < 0)
    {
        return open_error(errno, context);
    }
    timespec changedAt{};
    auto     identity{file_identity(pinned, context, &changedAt)};
    if (!identity)
        return std::unexpected(std::move(identity.error()));
    return OpenFile{std::move(pinned), std::move(*identity), changedAt};
}

domain::Result<OpenFile> open_file(const std::filesystem::path& path, const Context& context,
                                   const plugin::LocalFileIdentity* expected = nullptr)
{
    const auto pinned{pin_file(path, context)};
    if (!pinned)
        return std::unexpected(pinned.error());
    if (expected && !plugin::matches_local_file_identity(*expected, pinned->identity_))
        return fail(IntegrityFailure, "local_media.file_identity_changed", context);
    /* en: Open the checked, pinned regular file, not the path that could have been replaced since validation.
       zh_CN: 从已核验并固定的普通文件描述符打开，不重新按可能已被替换的原路径打开。 */
    const auto     descriptorPath{"/proc/self/fd/" + std::to_string(pinned->fd_.get())};
    FileDescriptor fd{::open(descriptorPath.c_str(), O_RDONLY | O_CLOEXEC | O_NONBLOCK | O_NOCTTY)};
    if (fd.get() < 0)
    {
        return open_error(errno, context);
    }
    timespec changedAt{};
    auto     identity{file_identity(fd, context, &changedAt)};
    if (!identity)
    {
        return std::unexpected(std::move(identity.error()));
    }
    if (!plugin::matches_local_file_identity(pinned->identity_, *identity))
    {
        return fail(IntegrityFailure, "local_media.file_identity_changed", context);
    }
    if (auto active{check_active(context)}; !active)
    {
        return std::unexpected(std::move(active.error()));
    }
    return OpenFile{std::move(fd), std::move(*identity), changedAt};
}

std::optional<data::LocalLyricsIdentity> selected_lyrics_identity(const plugin::LocalFileSelection& selection,
                                                                  const Context&                    context)
{
    if (!selection.selectedLyrics_)
        return std::nullopt;
    auto sibling{selection.path_};
    sibling.replace_extension(".lrc");
    /* en: Derive a name only to compare it with the explicit selection. Never probe an unselected sibling.
       zh_CN: 推导文件名只为核对明确选件，绝不探测未选中的相邻文件。 */
    if (sibling == selection.path_ || *selection.selectedLyrics_ != sibling)
        return std::nullopt;
    /* en: Capture identity only. Open the bytes separately if and when a lyrics request is made.
       zh_CN: 此处仅记录身份；真正请求歌词时才另行打开字节流。 */
    const auto file{pin_file(*selection.selectedLyrics_, context)};
    if (!file)
        return std::nullopt;
    const auto&               identity{file->identity_};
    const auto                parse{[](std::string_view text, std::uint64_t& value) {
        const auto* end{text.data() + text.size()};
        const auto  result{std::from_chars(text.data(), end, value)};
        return result.ec == std::errc{} && result.ptr == end;
    }};
    data::LocalLyricsIdentity lyrics{.size_ = identity.size_, .modifiedNs_ = identity.modifiedNs_};
    if (!parse(identity.deviceId_, lyrics.device_) || !parse(identity.inode_, lyrics.inode_))
        return std::nullopt;
    return lyrics;
}

class FileStream final : public audio::IByteStream
{
public:
    FileStream(FileDescriptor fd, off_t size, Context context,
               std::optional<plugin::LocalFileIdentity> lyricsIdentity = {})
        : fd_{std::move(fd)}, size_{size}, context_{std::move(context)}, lyricsIdentity_{std::move(lyricsIdentity)}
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
            /* en: Lyrics may be delivered immediately after this read. Reject in-place edits during I/O;
               playback streams retain their existing snapshot and cancellation behavior.
               zh_CN: 歌词可能在本次读取后立即交付，因此拒绝 I/O 期间的原地修改；播放流保留原有快照及取消行为。 */
            if (lyricsIdentity_)
            {
                const auto current{file_identity(fd_, context_)};
                if (!current)
                    return std::unexpected(current.error());
                if (!plugin::matches_local_file_identity(*lyricsIdentity_, *current))
                    return fail(IntegrityFailure, "lyrics.file_changed", context_);
            }
            position_ += read;
            return audio::ReadResult{.bytes_ = static_cast<std::size_t>(read), .status_ = audio::ReadStatus::Progress};
        }
        return fail(Cancelled, "stream.cancelled", context_);
    }

    FileDescriptor                           fd_;
    off_t                                    size_;
    Context                                  context_;
    std::optional<plugin::LocalFileIdentity> lyricsIdentity_;
    off_t                                    position_{};
};

bool has_flac_marker(const OpenFile& file)
{
    std::array<char, 4> header{};
    return ::pread(file.fd_.get(), header.data(), header.size(), 0) == 4 &&
           std::string_view{header.data(), header.size()} == "fLaC";
}

class LocalFileHost final : public plugin::LocalMediaHost
{
    struct Media
    {
        std::filesystem::path                    path_;
        plugin::LocalFileIdentity                identity_;
        plugin::LocalMediaDescription            description_;
        std::optional<data::LocalLyricsIdentity> lyrics_;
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
    explicit LocalFileHost(LocalAssetStore store = {}, bool requireFlac = false)
        : store_{std::move(store)}, requireFlac_{requireFlac}
    {
    }

private:
    LocalAssetStore                       store_;
    bool                                  requireFlac_{};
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
                                          .sizeBytes_   = stored.size_},
                    std::move(stored.lyrics_)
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
        /* en: Only the first selection is decoded before commit. Validate each remaining file
         * on the pinned descriptor before granting it, even when another bus client skipped CLI checks.
         * zh_CN: 提交前只解码首曲。即使其他总线客户端跳过命令行预检，仍在授权前用已固定的描述符核验后续文件。 */
        if (requireFlac_ && !has_flac_marker(*file))
            return fail(Unsupported, "local_media.expected_flac", context);
        const domain::LocalAssetId    asset{domain::Uuid::random_v4()};
        plugin::LocalMediaDescription description{
            .asset_       = asset,
            .displayName_ = selection.displayName_,
            .mediaType_   = {},
            .sizeBytes_   = file->identity_.size_,
        };
        const auto lyrics{selected_lyrics_identity(selection, context)};
        if (store_.stage_)
        {
            const auto& identity{file->identity_};
            return store_
                .stage_(asset, *context.provider_,
                        {selection.path_, selection.displayName_, identity.deviceId_, identity.inode_, identity.size_,
                         identity.modifiedNs_, lyrics},
                        context)
                .transform([&] { return std::move(description); });
        }
        Record record{
            *context.provider_, Media{selection.path_, std::move(file->identity_), description, lyrics}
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

    [[nodiscard]] domain::Result<LyricsInput> do_open_lyrics_input(domain::LocalAssetId asset,
                                                                   const Context&       context) override
    {
        const auto media{active_media(asset, context)};
        if (!media)
            return std::unexpected(media.error());
        auto file{open_file(media->path_, context, &media->identity_)};
        if (!file)
            return std::unexpected(std::move(file.error()));
        const auto input{[&](OpenFile&& source, LyricsInputKind kind, std::filesystem::path path) {
            const auto size{static_cast<off_t>(source.identity_.size_)};
            auto       revision{lyrics_revision(source)};
            return LyricsInput{
                kind, std::make_unique<FileStream>(std::move(source.fd_), size, context, std::move(source.identity_)),
                revision, [path = std::move(path), revision = std::move(revision), context]() -> Status {
                    /* en: Re-pin the pathname even on a cache hit, so replacing a sidecar after open cannot deliver old text.
                       zh_CN: 即使命中缓存也重新固定路径，避免开流后替换伴随文件时交付旧文本。 */
                    const auto pinned{pin_file(path, context)};
                    if (!pinned)
                        return std::unexpected(pinned.error());
                    if (lyrics_revision(*pinned) != revision)
                        return fail(IntegrityFailure, "lyrics.file_changed", context);
                    return {};
                }};
        }};
        if (const auto& lyrics{media->lyrics_}; lyrics)
        {
            auto sibling{media->path_};
            sibling.replace_extension(".lrc");
            if (sibling == media->path_)
                return fail(IntegrityFailure, "lyrics.invalid_association", context);
            const plugin::LocalFileIdentity expected{std::to_string(lyrics->device_), std::to_string(lyrics->inode_),
                                                     lyrics->size_, lyrics->modifiedNs_, std::nullopt};
            return open_file(sibling, context, &expected).transform([&](OpenFile&& sidecar) {
                return input(std::move(sidecar), LyricsInputKind::Sidecar, std::move(sibling));
            });
        }
        return input(std::move(*file), LyricsInputKind::Embedded, media->path_);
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

core::domain::Result<void> check_local_flac(const std::filesystem::path&          path,
                                            const core::domain::OperationContext& context)
{
    auto file{open_file(path, context)};
    if (!file)
        return std::unexpected{std::move(file.error())};
    if (!has_flac_marker(*file))
        return fail(Unsupported, "local_media.expected_flac", context);
    return {};
}

std::unique_ptr<core::plugin::LocalMediaHost> make_local_file_host()
{
    return std::make_unique<LocalFileHost>();
}

std::unique_ptr<core::plugin::LocalMediaHost> make_local_file_host(LocalAssetStore store, bool requireFlac)
{
    if (!store.stage_ || !store.load_ || !store.revoked_ || !store.change_)
        throw std::invalid_argument("LocalFileHost requires a complete persistent store");
    return std::make_unique<LocalFileHost>(std::move(store), requireFlac);
}

domain::Result<VersionedLocalMedia> snapshot_local_media(plugin::LocalMediaHost::ByteStream source,
                                                         const Context&                     context)
{
    if (auto active{check_active(context)}; !active)
        return std::unexpected{std::move(active.error())};
    if (!source)
        return fail(InvalidArgument, "local_media.stream_missing", context);
    const auto caps{source->capabilities()};
    /* en: shortcut: bound anonymous storage per attempt; revisit for larger files when resume needs a disk-backed path.
     * zh_CN: 临时限制单次匿名存储用量；续播需支持更大文件时再提供磁盘后端。 */
    if (!caps.readable_ || !caps.seekable_ || !caps.finite_ || !caps.size_ || *caps.size_ > kLocalMediaSnapshotLimit)
        return fail(Unsupported, "local_media.snapshot_requires_bounded_file", context);
    const auto start{source->seek({audio::SeekOrigin::Begin, 0})};
    if (!start)
        return std::unexpected{start.error()};
    if (start->position_ != 0)
        return fail(IntegrityFailure, "local_media.snapshot_rewind_failed", context);

    FileDescriptor fd{
        static_cast<int>(::syscall(SYS_memfd_create, "toneferry-local-media", MFD_CLOEXEC | MFD_ALLOW_SEALING))};
    if (fd.get() < 0)
        return fail(StreamOpenFailed, "local_media.snapshot_open_failed", context);
    crypto_hash_sha256_state   hash{};
    constexpr std::string_view kVersionDomain{"ToneFerry.LocalMedia.Full.v1\n"};
    if (sodium_init() < 0 || crypto_hash_sha256_init(&hash) != 0 ||
        crypto_hash_sha256_update(&hash, reinterpret_cast<const unsigned char*>(kVersionDomain.data()),
                                  kVersionDomain.size()) != 0)
        return fail(Internal, "local_media.snapshot_hash_failed", context);

    std::array<std::byte, 64 * 1024> buffer{};
    auto                             remaining{static_cast<std::size_t>(*caps.size_)};
    while (remaining)
    {
        if (auto active{check_active(context)}; !active)
            return std::unexpected{std::move(active.error())};
        const auto read{source->read(std::span{buffer}.first(std::min(remaining, buffer.size())))};
        if (!read)
            return std::unexpected{read.error()};
        if (read->status_ != audio::ReadStatus::Progress)
            return fail(IntegrityFailure, "local_media.snapshot_incomplete", context);
        const auto chunk{std::span<const std::byte>{buffer}.first(read->bytes_)};
        for (auto pending{chunk}; !pending.empty();)
        {
            if (auto active{check_active(context)}; !active)
                return std::unexpected{std::move(active.error())};
            const auto written{::write(fd.get(), pending.data(), pending.size())};
            if (written < 0 && errno == EINTR)
                continue;
            if (written <= 0)
                return fail(StreamOpenFailed, "local_media.snapshot_write_failed", context);
            pending = pending.subspan(static_cast<std::size_t>(written));
        }
        if (crypto_hash_sha256_update(&hash, reinterpret_cast<const unsigned char*>(chunk.data()), chunk.size()) != 0)
            return fail(Internal, "local_media.snapshot_hash_failed", context);
        remaining -= chunk.size();
    }

    /* en: The key and decoder must refer to the same bytes even if someone edits the source after hashing.
     * zh_CN: 即使源文件在计算键之后被修改，版本键与解码器也必须指向同一份字节。 */
    if (::fcntl(fd.get(), F_ADD_SEALS, F_SEAL_SEAL | F_SEAL_SHRINK | F_SEAL_GROW | F_SEAL_WRITE) != 0)
        return fail(StreamOpenFailed, "local_media.snapshot_seal_failed", context);
    std::array<unsigned char, crypto_hash_sha256_BYTES> digest{};
    if (crypto_hash_sha256_final(&hash, digest.data()) != 0)
        return fail(Internal, "local_media.snapshot_hash_failed", context);
    if (auto active{check_active(context)}; !active)
        return std::unexpected{std::move(active.error())};

    domain::Uuid::Bytes bytes{};
    std::ranges::copy_n(digest.begin(), bytes.size(), bytes.begin());
    bytes[6] = (bytes[6] & 0x0f) | 0x80;
    bytes[8] = (bytes[8] & 0x3f) | 0x80;
    return VersionedLocalMedia{domain::MediaVersionId{domain::Uuid{bytes}},
                               std::make_unique<FileStream>(std::move(fd), static_cast<off_t>(*caps.size_), context)};
}

} /* namespace tone_ferry::platform::arch */
