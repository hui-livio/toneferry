export module ToneFerry.Platform.FFmpeg.LocalFlacDecoder;

import std;
import ToneFerry.Core.Audio;
import ToneFerry.Core.Domain;

export namespace tone_ferry::platform::ffmpeg
{

/** en: Consumes a borrowed PCM block synchronously in its decoded format.
 * zh_CN: 同步消费解码格式的借用 PCM 块。
 */
using PcmSink = std::function<core::audio::Status(core::audio::PcmFormat, core::audio::PcmView)>;

/** en: Audio-thread target in milliseconds on a fresh FLAC stream. Only seekable streams with a known duration report it (rounded up). A nonzero target requires that capability; physical EOF yields no PCM.
 * zh_CN: 在 Audio 线程对新 FLAC 流按毫秒定位。仅在可定位且已知时长时回调向上取整的毫秒数；非零目标要求此能力，定位到实际曲尾时不交付 PCM。
 */
struct FlacPosition
{
    std::uint32_t                      targetMs_{};
    std::function<void(std::uint32_t)> onDuration_{};
};

/** en: Owned import fields. Empty values mean no usable tag. Artist order follows the demuxer.
 * zh_CN: 导入字段自有数据，空值表示标签不可用，艺术家沿用解复用器顺序。 */
struct LocalFlacMetadata
{
    std::string              title_{};
    std::vector<std::string> artists_{};
    std::string              album_{};
};

/* en: Match the conventional implementation unit that includes the FFmpeg C headers.
 * zh_CN: 与包含 FFmpeg C 头文件的传统实现单元使用相同链接方式。
 */
extern "C++"
{
    /**
 * en: Decode from the current position on Audio, passing borrowed mono or stereo S16 at the source rate. Stop on sink or read failure, cancellation, or deadline; share cancellation with the stream.
 * en: Only the FLAC audio stream is decoded; embedded cover pictures are ignored.
 * zh_CN: 在 Audio 域从流当前位置解码；只解码 FLAC 音频流，忽略内嵌封面。
 * zh_CN: 交付原采样率的 S16 单声道或立体声 PCM 块，借用数据只在回调内有效。
 * zh_CN: 消费者拒绝、读取失败、取消或到期时结束解码。取消令牌应与宿主字节流共享取消范围。
 */
    [[nodiscard]] core::audio::Status decode_local_flac(
        core::audio::IByteStream& stream, const core::domain::CancellationToken& cancellation, const PcmSink& sink,
        core::domain::SteadyTimePoint deadline = core::domain::SteadyTimePoint::max(), FlacPosition position = {});

    /** en: On Plugin, borrow a dedicated authorized stream at byte zero. Read only FLAC metadata.
     * Skip invalid or oversized UTF-8 values (1024 bytes per field, up to 32 artists).
     * Return an error for invalid input, cancellation, expiry or demuxer failure.
     * zh_CN: 在 Plugin 域借用位于字节零的独立授权流，仅读 FLAC 元数据。跳过非法或超限的 UTF-8 值
     * （每字段 1024 字节，最多 32 位艺术家）。输入无效、取消、到期或解复用失败返回错误。 */
    [[nodiscard]] core::domain::Result<LocalFlacMetadata>
    read_local_flac_metadata(core::audio::IByteStream& stream, const core::domain::OperationContext& context);

    /** en: Read the LYRICS (or UNSYNCEDLYRICS) FLAC comment from a dedicated authorized stream at byte zero.
     * Does not decode audio or open other inputs. Returns owned text, NotFound for a missing tag, or an error
     * on cancellation, invalid input, failed I/O or a value exceeding maxBytes. Use outside the Audio domain.
     * zh_CN: 从位于字节零的专用授权流读取 FLAC 的 LYRICS（或 UNSYNCEDLYRICS）标签。不解码音频，
     * 不打开其他输入。返回自有文本；缺少标签返回 NotFound；取消、坏输入、读取失败或超出 maxBytes 返回错误。
     * 在 Audio 域外调用。 */
    [[nodiscard]] core::domain::Result<std::string>
    read_local_flac_lyrics(core::audio::IByteStream& stream, const core::domain::OperationContext& context,
                           std::size_t maxBytes);

    /**
 * en: Submit authorized FLAC in the started output's negotiated format. Success means submission, not drain. The caller stops the output and discards the tail on failure; onFirstPcm fires once after acceptance.
 * zh_CN: 用已启动输出协商的格式提交经授权的 FLAC。
 * zh_CN: 在 Audio 域串行调用。返回成功表示设备已接收全部 PCM，消费完毕由调用方另行确认。
 * zh_CN: 调用方负责设备的启停。失败或取消后调用方须停止该次输出并丢弃设备内的尾部。
 * en: beforeWrite may wait for retained-output controls on Audio; failure aborts submission. Its wait is excluded from the stall budget, not the operation deadline.
 * zh_CN: onFirstPcm 在 Audio 域首次有 PCM 被接收时调用一次。beforeWrite 可等待保留输出的控制，失败终止提交；等待不计入停滞预算，但仍受操作截止时间约束。
 */
    [[nodiscard]] core::audio::Status
    submit_local_flac(core::audio::IByteStream& stream, core::audio::IAudioOutput& output,
                      core::audio::PcmFormat outputFormat, const core::domain::OperationContext& operation,
                      std::function<void()> onFirstPcm = {}, std::function<core::audio::Status()> beforeWrite = {},
                      FlacPosition position = {});
}

} /* namespace tone_ferry::platform::ffmpeg */
