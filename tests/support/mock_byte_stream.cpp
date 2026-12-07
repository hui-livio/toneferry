module ToneFerry.Test.MockByteStream;

import std;
import ToneFerry.Core.Audio;
import ToneFerry.Core.Domain;

namespace tone_ferry::core::audio::test
{
namespace
{

std::unexpected<domain::ServiceError> error(domain::ErrorCode code, const char* key)
{
    return std::unexpected(domain::ServiceError{.code_ = code, .messageKey_ = key, .safeDetails_ = {}});
}

}  // namespace

MockByteStream::MockByteStream(std::vector<std::byte> bytes, std::vector<std::size_t> readLimits, bool seekable)
    : bytes_(std::move(bytes)), readLimits_(std::move(readLimits)), seekable_(seekable)
{
}

StreamCapabilities MockByteStream::capabilities() const noexcept
{
    return {.readable_ = true, .seekable_ = seekable_, .finite_ = true, .size_ = bytes_.size()};
}

domain::Result<ReadResult> MockByteStream::read_raw(std::span<std::byte> buffer)
{
    if (cancelled_.load())
    {
        return error(domain::ErrorCode::Cancelled, "stream.cancelled");
    }
    if (position_ == bytes_.size())
    {
        return ReadResult{.status_ = ReadStatus::EndOfStream};
    }
    if (buffer.empty())
    {
        return error(domain::ErrorCode::InvalidArgument, "stream.empty_buffer");
    }
    const auto limit = nextLimit_ < readLimits_.size() ? readLimits_[nextLimit_++] : buffer.size();
    if (limit == 0)
    {
        return ReadResult{.status_ = ReadStatus::WouldBlock};
    }
    const auto count = std::min({buffer.size(), bytes_.size() - position_, limit});
    std::ranges::copy(std::span{bytes_}.subspan(position_, count), buffer.begin());
    position_ += count;
    return ReadResult{.bytes_ = count, .status_ = ReadStatus::Progress};
}

domain::Result<SeekResult> MockByteStream::seek(SeekTarget target)
{
    if (cancelled_.load())
    {
        return error(domain::ErrorCode::Cancelled, "stream.cancelled");
    }
    if (!seekable_)
    {
        return error(domain::ErrorCode::Unsupported, "stream.seek_unsupported");
    }
    const auto   size = static_cast<std::int64_t>(bytes_.size());
    std::int64_t base = 0;
    switch (target.origin_)
    {
    case SeekOrigin::Begin:
        break;
    case SeekOrigin::Current:
        base = static_cast<std::int64_t>(position_);
        break;
    case SeekOrigin::End:
        base = size;
        break;
    default:
        return error(domain::ErrorCode::InvalidArgument, "stream.invalid_seek");
    }
    if (target.offset_ < -base || target.offset_ > size - base)
    {
        return error(domain::ErrorCode::InvalidArgument, "stream.invalid_seek");
    }
    position_ = static_cast<std::size_t>(base + target.offset_);
    return SeekResult{.position_ = position_};
}

domain::Result<void> MockByteStream::cancel()
{
    cancelled_.store(true);
    return {};
}

}  // namespace tone_ferry::core::audio::test
