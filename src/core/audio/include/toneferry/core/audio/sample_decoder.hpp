#pragma once

#include "toneferry/core/audio/audio_output.hpp"

#include <cstddef>
#include <span>
#include <vector>

namespace toneferry::core::audio {

/// 内嵌样例的整段交错 PCM；仅用于有界的首播预览，不是流式解码结果。
/// Complete interleaved PCM for the bundled sample; not a streaming decoder result.
struct DecodedSample {
    static constexpr PcmFormat format = {
        .sampleRate = 44'100,
        .layout     = ChannelLayout::Stereo,
        .sampleType = SampleType::Signed16,
    };
    std::vector<std::byte> pcm;

    /// 返回完整 PCM 帧数。 / Returns the number of whole PCM frames.
    [[nodiscard]] std::size_t frameCount() const noexcept { return pcm.size() / format.bytesPerFrame(); }
};

/// 从内存解码随包 FLAC，不接受路径或 URL；仅支持样例格式，且限制输入和 PCM 大小。
/// Decodes the bundled FLAC from bounded memory, without paths or URLs; only the sample format is supported.
/// 在解码线程调用。 / Call from a decode worker, not the UI thread.
[[nodiscard]] domain::Result<DecodedSample> decodeBundledSample(std::span<const std::byte> encoded);

}  // namespace toneferry::core::audio
