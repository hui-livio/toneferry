export module toneferry.core.audio.sample_decoder;

import std;
import toneferry.core.audio;
import toneferry.core.domain;

export namespace toneferry::core::audio {

/**
 * @brief Complete interleaved PCM for the bundled sample; not a streaming decoder result.
 * zh_CN: 内嵌样例的整段交错 PCM；仅用于有界的首播预览，不是流式解码结果。
 */
struct DecodedSample {
    static constexpr PcmFormat format = {
        .sampleRate = 44'100,
        .layout     = ChannelLayout::Stereo,
        .sampleType = SampleType::Signed16,
    };
    std::vector<std::byte> pcm;

    /**
     * @brief Returns the number of whole PCM frames.
     * zh_CN: 返回完整 PCM 帧数。
     */
    [[nodiscard]] std::size_t frameCount() const noexcept { return pcm.size() / format.bytesPerFrame(); }
};

/* The implementation is a conventional TU so FFmpeg headers can have C linkage. */
extern "C++" {
/**
 * @brief Decodes the bundled FLAC from bounded memory.
 * zh_CN: 从内存解码随包 FLAC，不接受路径或 URL；仅支持样例格式，且限制输入和 PCM 大小。
 * zh_CN: 在解码线程调用。
 */
[[nodiscard]] domain::Result<DecodedSample> decodeBundledSample(std::span<const std::byte> encoded);
}

} /* namespace toneferry::core::audio */
