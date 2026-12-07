export module ToneFerry.Test.MockByteStream;

import std;
import ToneFerry.Core.Audio;
import ToneFerry.Core.Domain;

export namespace tone_ferry::core::audio::test
{

/**
 * @brief Finite in-memory stream with one serialized reader and cross-thread cancellation.
 * zh_CN: 单个消费者串行读取和定位；可从其他线程取消，已开始的读取可能完成。
 */
class MockByteStream : public IByteStream
{
public:
    /**
     * @brief Script per-read byte limits. Zero returns WouldBlock; exhaustion removes the limit.
     * zh_CN: 仅在有剩余数据且缓冲非空时消费一步；EOF 优先于脚本，seek 不重置脚本。
     */
    explicit MockByteStream(std::vector<std::byte> bytes, std::vector<std::size_t> readLimits = {},
                            bool seekable = true);
    [[nodiscard]] domain::Result<SeekResult> seek(SeekTarget target) override;
    [[nodiscard]] StreamCapabilities capabilities() const noexcept override;
    [[nodiscard]] domain::Result<void> cancel() override;

private:
    [[nodiscard]] domain::Result<ReadResult> read_raw(std::span<std::byte> buffer) override;
    std::vector<std::byte>   bytes_;
    std::vector<std::size_t> readLimits_;
    bool                     seekable_;
    std::size_t              position_  = 0;
    std::size_t              nextLimit_ = 0;
    std::atomic_bool         cancelled_{false};
};

} /* namespace tone_ferry::core::audio::test */
