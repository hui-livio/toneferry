export module ToneFerry.Core.Audio.SampleDecoder;

import std;
import ToneFerry.Core.Audio;
import ToneFerry.Core.Domain;

export namespace tone_ferry::core::audio
{

/**
 * @brief Complete interleaved PCM for the bundled sample; not a streaming decoder result.
 * zh_CN: 内嵌样例的整段交错 PCM；仅用于有界的首播预览，不是流式解码结果。
 */
struct DecodedSample
{
    static constexpr PcmFormat kFormat = {
        .sampleRate_ = 44'100,
        .layout_     = ChannelLayout::Stereo,
        .sampleType_ = SampleType::Signed16,
    };
    std::vector<std::byte> pcm_;

    /**
     * @brief Returns the number of whole PCM frames.
     * zh_CN: 返回完整 PCM 帧数。
     */
    [[nodiscard]] std::size_t frame_count() const noexcept
    {
        return pcm_.size() / kFormat.bytes_per_frame();
    }
};

/* The implementation is a conventional TU so FFmpeg headers can have C linkage. */
extern "C++"
{
    /**
 * @brief Decodes the bundled FLAC from bounded memory.
 * zh_CN: 从内存解码随包 FLAC，不接受路径或 URL；仅支持样例格式，且限制输入和 PCM 大小。
 * zh_CN: 在解码线程调用。
 */
    [[nodiscard]] domain::Result<DecodedSample> decode_bundled_sample(std::span<const std::byte> encoded);
}

} /* namespace tone_ferry::core::audio */
