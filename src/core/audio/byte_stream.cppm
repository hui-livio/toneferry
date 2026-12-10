export module ToneFerry.Core.Audio:ByteStream;

import std;
import ToneFerry.Core.Domain;

export namespace tone_ferry::core::audio
{

/**
 * @brief Reports byte-stream read progress.
 * zh_CN: 短读不等于已到流末尾；调用方还必须检查读取状态。
 */
enum class ReadStatus : std::uint8_t
{
    Progress,
    WouldBlock,
    EndOfStream,
};

struct ReadResult
{
    std::size_t bytes_  = 0;
    ReadStatus  status_ = ReadStatus::Progress;

    [[nodiscard]] constexpr bool is_valid_for(std::size_t bufferSize) const noexcept
    {
        if (bytes_ > bufferSize)
        {
            return false;
        }
        switch (status_)
        {
        case ReadStatus::Progress:
            return bytes_ > 0;
        case ReadStatus::WouldBlock:
        case ReadStatus::EndOfStream:
            return bytes_ == 0;
        }
        return false;
    }
};

enum class SeekOrigin : std::uint8_t
{
    Begin,
    Current,
    End,
};

struct SeekTarget
{
    SeekOrigin   origin_ = SeekOrigin::Begin;
    std::int64_t offset_ = 0;
};

struct SeekResult
{
    std::uint64_t position_ = 0;
};

struct StreamCapabilities
{
    bool                         readable_ = true;
    bool                         seekable_ = false;
    bool                         finite_   = true;
    std::optional<std::uint64_t> size_;
};

/**
 * @brief Provides controlled byte input to a demuxer.
 * zh_CN: 实现自行管理底层资源，不得保留调用方的缓冲区。
 */
class IByteStream
{
public:
    virtual ~IByteStream() = default;

    /**
     * @brief Reads bytes and validates the adapter result.
     * zh_CN: 公开读取入口在返回前始终校验适配器的读取结果。
     */
    [[nodiscard]] domain::Result<ReadResult> read(std::span<std::byte> buffer)
    {
        const auto result = read_raw(buffer);
        if (!result.has_value())
        {
            return std::unexpected(result.error());
        }
        if (!result->is_valid_for(buffer.size()))
        {
            return std::unexpected(domain::ServiceError{
                .code_        = domain::ErrorCode::InvalidArgument,
                .messageKey_  = "stream.invalid_read_result",
                .safeDetails_ = {},
            });
        }
        return *result;
    }

    [[nodiscard]] virtual domain::Result<SeekResult> seek(SeekTarget target) = 0;
    [[nodiscard]] virtual StreamCapabilities capabilities() const noexcept   = 0;
    [[nodiscard]] virtual domain::Result<void> cancel()                      = 0;

protected:
    /**
     * @brief Reads bytes in the adapter before validation.
     * zh_CN: 适配器实现返回原始结果；调用方不能绕过公开入口的校验。
     */
    [[nodiscard]] virtual domain::Result<ReadResult> read_raw(std::span<std::byte> buffer) = 0;
};

/**
 * @brief Reads bytes through the checked entry point.
 * zh_CN: 解复用器和 AVIO 适配器统一通过此入口读取并校验结果。
 */
[[nodiscard]] inline domain::Result<ReadResult> read_validated(IByteStream& stream, std::span<std::byte> buffer)
{
    return stream.read(buffer);
}

} /* namespace tone_ferry::core::audio */
