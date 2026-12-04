module toneferry.test.mock_byte_stream;

import std;
import toneferry.core.audio;
import toneferry.core.domain;

namespace toneferry::core::audio::test {
namespace {

std::unexpected<domain::ServiceError> error(domain::ErrorCode code, const char* key) {
    return std::unexpected(domain::ServiceError{.code = code, .messageKey = key, .safeDetails = {}});
}

}  // namespace

MockByteStream::MockByteStream(std::vector<std::byte> bytes, std::vector<std::size_t> readLimits, bool seekable)
    : bytes_(std::move(bytes)), readLimits_(std::move(readLimits)), seekable_(seekable) {}

StreamCapabilities MockByteStream::capabilities() const noexcept {
    return {.readable = true, .seekable = seekable_, .finite = true, .size = bytes_.size()};
}

domain::Result<ReadResult> MockByteStream::readRaw(std::span<std::byte> buffer) {
    if (cancelled_.load()) {
        return error(domain::ErrorCode::Cancelled, "stream.cancelled");
    }
    if (position_ == bytes_.size()) {
        return ReadResult{.status = ReadStatus::EndOfStream};
    }
    if (buffer.empty()) {
        return error(domain::ErrorCode::InvalidArgument, "stream.empty_buffer");
    }
    const auto limit = nextLimit_ < readLimits_.size() ? readLimits_[nextLimit_++] : buffer.size();
    if (limit == 0) {
        return ReadResult{.status = ReadStatus::WouldBlock};
    }
    const auto count = std::min({buffer.size(), bytes_.size() - position_, limit});
    std::ranges::copy(std::span{bytes_}.subspan(position_, count), buffer.begin());
    position_ += count;
    return ReadResult{.bytes = count, .status = ReadStatus::Progress};
}

domain::Result<SeekResult> MockByteStream::seek(SeekTarget target) {
    if (cancelled_.load()) {
        return error(domain::ErrorCode::Cancelled, "stream.cancelled");
    }
    if (!seekable_) {
        return error(domain::ErrorCode::Unsupported, "stream.seek_unsupported");
    }
    const auto   size = static_cast<std::int64_t>(bytes_.size());
    std::int64_t base = 0;
    switch (target.origin) {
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
    if (target.offset < -base || target.offset > size - base) {
        return error(domain::ErrorCode::InvalidArgument, "stream.invalid_seek");
    }
    position_ = static_cast<std::size_t>(base + target.offset);
    return SeekResult{.position = position_};
}

domain::Result<void> MockByteStream::cancel() {
    cancelled_.store(true);
    return {};
}

}  // namespace toneferry::core::audio::test
