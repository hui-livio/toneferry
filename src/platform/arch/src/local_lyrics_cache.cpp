module;

#include <cerrno>
#include <fcntl.h>
#include <linux/memfd.h>
#include <sys/stat.h>
#include <sys/syscall.h>
#include <unistd.h>

module ToneFerry.Platform.Arch.LocalLyricsCache;

import std;
import ToneFerry.Core.Application;
import ToneFerry.Core.Plugin;

namespace tone_ferry::platform::arch
{
namespace
{
using Key = core::plugin::LocalMediaHost::LyricsCacheKey;
constexpr std::size_t kMaxEntries{32};
constexpr std::size_t kMaxTotalBytes{2 * 1024 * 1024};

class CacheFile
{
public:
    explicit CacheFile(int fd) noexcept : fd_{fd}
    {
    }

    CacheFile(CacheFile&& other) noexcept : fd_{std::exchange(other.fd_, -1)}
    {
    }

    CacheFile(const CacheFile&)            = delete;
    CacheFile& operator=(const CacheFile&) = delete;

    ~CacheFile()
    {
        if (fd_ >= 0)
            static_cast<void>(::close(fd_));
    }

    int fd() const noexcept
    {
        return fd_;
    }

private:
    int fd_;
};

std::optional<CacheFile> seal_text(std::string_view text)
{
    CacheFile file{static_cast<int>(::syscall(SYS_memfd_create, "toneferry-lyrics", MFD_CLOEXEC | MFD_ALLOW_SEALING))};
    if (file.fd() < 0 || ::fchmod(file.fd(), S_IRUSR | S_IWUSR) != 0)
        return std::nullopt;
    while (!text.empty())
    {
        const auto written{::write(file.fd(), text.data(), text.size())};
        if (written < 0 && errno == EINTR)
            continue;
        if (written <= 0)
            return std::nullopt;
        text.remove_prefix(static_cast<std::size_t>(written));
    }
    /* en: Publish only immutable, entirely written bodies; no cache pathname may survive the process.
       zh_CN: 只发布已完整写入且不可变的正文，不留下进程退出后仍存在的缓存路径。 */
    if (::fcntl(file.fd(), F_ADD_SEALS, F_SEAL_WRITE | F_SEAL_GROW | F_SEAL_SHRINK | F_SEAL_SEAL) < 0)
        return std::nullopt;
    return file;
}
} /* namespace */

struct LocalLyricsCache::Impl
{
    struct Entry
    {
        Key         key_;
        CacheFile   file_;
        std::size_t size_;
    };

    std::list<Entry> entries_;
    std::size_t      bytes_{};
};

LocalLyricsCache::LocalLyricsCache() : impl_{std::make_unique<Impl>()}
{
}

LocalLyricsCache::~LocalLyricsCache() = default;

std::optional<std::string> LocalLyricsCache::find(const Key& key)
{
    auto&      entries{impl_->entries_};
    const auto entry{std::ranges::find(entries, key, &Impl::Entry::key_)};
    if (entry == entries.end())
        return std::nullopt;
    std::string text(entry->size_, '\0');
    std::size_t position{};
    while (position < text.size())
    {
        const auto read{
            ::pread(entry->file_.fd(), text.data() + position, text.size() - position, static_cast<off_t>(position))};
        if (read < 0 && errno == EINTR)
            continue;
        if (read <= 0)
        {
            impl_->bytes_ -= entry->size_;
            entries.erase(entry);
            return std::nullopt;
        }
        position += static_cast<std::size_t>(read);
    }
    entries.splice(entries.begin(), entries, entry);
    return text;
}

void LocalLyricsCache::remember(const Key& key, std::string_view text) noexcept
try
{
    if (text.empty() || text.size() > core::application::kMaxLyricsTextBytes)
        return;
    auto&      entries{impl_->entries_};
    const auto previous{std::ranges::find(entries, key, &Impl::Entry::key_)};
    auto       file{seal_text(text)};
    if (!file)
        return;
    /* en: A failed replacement leaves the old entry intact. A successful one can repair an unusable body.
       zh_CN: 替换失败保留旧条目；成功则可修复不可用正文。 */
    entries.emplace_front(key, std::move(*file), text.size());
    impl_->bytes_ += text.size();
    if (previous != entries.end())
    {
        impl_->bytes_ -= previous->size_;
        entries.erase(previous);
    }
    while (entries.size() > kMaxEntries || impl_->bytes_ > kMaxTotalBytes)
    {
        impl_->bytes_ -= entries.back().size_;
        entries.pop_back();
    }
}
catch (const std::bad_alloc&)
{
    /* en: If bookkeeping cannot allocate, the unopened or unpublished entry is not needed for playback.
       zh_CN: 若缓存元数据无法分配，放弃未发布缓存，不影响播放。 */
}

void LocalLyricsCache::clear() noexcept
{
    impl_->entries_.clear();
    impl_->bytes_ = 0;
}
} /* namespace tone_ferry::platform::arch */
