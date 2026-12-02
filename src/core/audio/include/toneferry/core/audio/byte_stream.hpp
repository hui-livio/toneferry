#pragma once

#include "toneferry/core/domain/service_error.hpp"

#include <cstddef>
#include <cstdint>
#include <optional>
#include <span>

namespace toneferry::core::audio {

/// Outcome of a read that may make progress without reaching EOF.
/// A short read is not EOF; callers must inspect the status as well.
enum class ReadStatus : std::uint8_t {
    Progress,
    WouldBlock,
    EndOfStream,
};

struct ReadResult {
    std::size_t bytes  = 0;
    ReadStatus  status = ReadStatus::Progress;

    [[nodiscard]] constexpr bool isValidFor(std::size_t bufferSize) const noexcept {
        if (bytes > bufferSize) {
            return false;
        }
        switch (status) {
        case ReadStatus::Progress:
            return bytes > 0;
        case ReadStatus::WouldBlock:
        case ReadStatus::EndOfStream:
            return bytes == 0;
        }
        return false;
    }
};

enum class SeekOrigin : std::uint8_t {
    Begin,
    Current,
    End,
};

struct SeekTarget {
    SeekOrigin   origin = SeekOrigin::Begin;
    std::int64_t offset = 0;
};

struct SeekResult {
    std::uint64_t position = 0;
};

struct StreamCapabilities {
    bool                         readable = true;
    bool                         seekable = false;
    bool                         finite   = true;
    std::optional<std::uint64_t> size;
};

/// Controlled byte input consumed by the demuxer.
/// Implementations own their resources and must not retain the caller's buffer.
class IByteStream {
public:
    virtual ~IByteStream() = default;

    /// The public read path always validates adapter output before returning it.
    [[nodiscard]] domain::Result<ReadResult> read(std::span<std::byte> buffer) {
        const auto result = readRaw(buffer);
        if (!result.has_value()) {
            return std::unexpected(result.error());
        }
        if (!result->isValidFor(buffer.size())) {
            return std::unexpected(domain::ServiceError{
                .code        = domain::ErrorCode::InvalidArgument,
                .messageKey  = "stream.invalid_read_result",
                .safeDetails = {},
            });
        }
        return *result;
    }
    [[nodiscard]] virtual domain::Result<SeekResult> seek(SeekTarget target) = 0;
    [[nodiscard]] virtual StreamCapabilities capabilities() const noexcept   = 0;
    [[nodiscard]] virtual domain::Result<void> cancel()                      = 0;

protected:
    /// Adapter implementations provide raw results; consumers cannot bypass read validation.
    [[nodiscard]] virtual domain::Result<ReadResult> readRaw(std::span<std::byte> buffer) = 0;
};

/// Single checked read entry point for demuxer/AVIO adapters.
[[nodiscard]] inline domain::Result<ReadResult> readValidated(IByteStream& stream, std::span<std::byte> buffer) {
    return stream.read(buffer);
}

}  // namespace toneferry::core::audio
