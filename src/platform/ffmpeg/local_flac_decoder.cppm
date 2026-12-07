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
 * zh_CN: 消费者拒绝、读取失败、取消或到期时结束解码。取消令牌应与宿主字节流共享取消范围。
 */
[[nodiscard]] core::audio::Status
decode_local_flac(core::audio::IByteStream& stream, const core::domain::CancellationToken& cancellation,
                  const PcmSink& sink, core::domain::SteadyTimePoint deadline = core::domain::SteadyTimePoint::max());

/**
 * @brief Submit a complete authorized local track using the already-started output's negotiated format.
 * zh_CN: 在 Audio 域串行调用。返回成功表示设备已接收全部 PCM，消费完毕由调用方另行确认。
 * zh_CN: 调用方负责设备的启停。失败或取消后调用方须停止该次输出并丢弃设备内的尾部。
 * zh_CN: onFirstPcm 在 Audio 域首次有 PCM 被接收时调用一次。
 */
[[nodiscard]] core::audio::Status submit_local_flac(core::audio::IByteStream& stream, core::audio::IAudioOutput& output,
                                                    core::audio::PcmFormat                outputFormat,
                                                    const core::domain::OperationContext& operation,
                                                    std::function<void()>                 onFirstPcm = {});
}

} /* namespace tone_ferry::platform::ffmpeg */
