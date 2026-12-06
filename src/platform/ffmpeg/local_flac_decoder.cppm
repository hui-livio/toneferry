export module ToneFerry.Platform.FFmpeg.LocalFlacDecoder;

import std;
import ToneFerry.Core.Audio;
import ToneFerry.Core.Domain;

export namespace tone_ferry::platform::ffmpeg {

using PcmSink = std::function<core::audio::Status(core::audio::PcmFormat, core::audio::PcmView)>;

/* Match the conventional implementation unit that includes FFmpeg's C headers. */
extern "C++" {
/**
 * @brief Decode a finite local FLAC from its current byte position on the Audio domain.
 * zh_CN: 交付原采样率的 S16 单声道或立体声 PCM 块，借用数据只在回调内有效。
 * zh_CN: 消费者拒绝、读取失败或取消时结束解码。取消令牌应与宿主字节流共享取消范围。
 */
[[nodiscard]] core::audio::Status decode_local_flac(core::audio::IByteStream&              stream,
                                                    const core::domain::CancellationToken& cancellation,
                                                    const PcmSink&                         sink);
}

} /* namespace tone_ferry::platform::ffmpeg */
