#include <cerrno>

extern "C"
{
#include <libavcodec/avcodec.h>
#include <libavformat/avformat.h>
#include <libavutil/avstring.h>
#include <libavutil/dict.h>
#include <libavutil/mem.h>
}

import std;
import ToneFerry.Core.Audio;
import ToneFerry.Core.Domain;
import ToneFerry.Platform.FFmpeg.LocalFlacDecoder;

namespace tone_ferry::platform::ffmpeg
{
namespace
{

namespace audio  = core::audio;
namespace domain = core::domain;
using enum domain::ErrorCode;

constexpr std::size_t kReadBudget{32 * 1024 * 1024};

std::unexpected<domain::ServiceError> fail(domain::ErrorCode code, std::string key)
{
    return std::unexpected(domain::ServiceError{.code_ = code, .messageKey_ = std::move(key), .safeDetails_ = {}});
}

struct LocalInput
{
    audio::IByteStream&                 stream_;
    const domain::CancellationToken&    cancellation_;
    const domain::SteadyTimePoint       deadline_;
    std::optional<domain::ServiceError> error_;
    std::size_t                         remaining_{kReadBudget};
    bool                                budgetExceeded_{};
    bool                                callbackFailed_{};
    bool                                wouldBlock_{};

    [[nodiscard]] audio::Status status()
    {
        if (cancellation_.is_cancelled())
        {
            return fail(Cancelled, "stream.cancelled");
        }
        if (expired())
        {
            return fail(DeadlineExceeded, "audio.flac_deadline_exceeded");
        }
        if (error_)
        {
            return std::unexpected(std::move(*error_));
        }
        if (callbackFailed_)
        {
            return fail(StreamOpenFailed, "stream.read_failed");
        }
        if (budgetExceeded_)
        {
            return fail(DecodeFailed, "audio.flac_read_budget_exceeded");
        }
        if (wouldBlock_)
        {
            return fail(Busy, "stream.local_would_block");
        }
        return {};
    }

    [[nodiscard]] bool expired() const noexcept
    {
        return domain::SteadyTimePoint::clock::now() >= deadline_;
    }

    static std::int64_t seek(void* opaque, std::int64_t offset, int whence) noexcept
    {
        auto& input{*static_cast<LocalInput*>(opaque)};
        if (input.cancellation_.is_cancelled() || input.expired())
        {
            return AVERROR_EXIT;
        }
        try
        {
            whence &= ~AVSEEK_FORCE;
            if (whence == AVSEEK_SIZE)
            {
                const auto size{input.stream_.capabilities().size_};
                return size && std::in_range<std::int64_t>(*size) ? static_cast<std::int64_t>(*size) : AVERROR(ENOSYS);
            }
            if (whence != SEEK_SET)
            {
                return AVERROR(ENOSYS);
            }
            auto result{input.stream_.seek({audio::SeekOrigin::Begin, offset})};
            if (!result)
            {
                input.error_.emplace(std::move(result.error()));
                return AVERROR(EIO);
            }
            return std::in_range<std::int64_t>(result->position_) ? static_cast<std::int64_t>(result->position_)
                                                                  : AVERROR(EOVERFLOW);
        }
        catch (...)
        {
            input.callbackFailed_ = true;
            return AVERROR(EIO);
        }
    }

    static int read(void* opaque, std::uint8_t* buffer, int capacity) noexcept
    {
        auto& input{*static_cast<LocalInput*>(opaque)};
        if (input.cancellation_.is_cancelled() || input.expired())
        {
            return AVERROR_EXIT;
        }
        if (input.error_ || input.callbackFailed_ || input.wouldBlock_)
        {
            return AVERROR(EIO);
        }
        if (capacity <= 0)
        {
            return AVERROR(EINVAL);
        }
        if (input.remaining_ == 0)
        {
            input.budgetExceeded_ = true;
            return AVERROR(EFBIG);
        }
        const auto available{std::min(input.remaining_, static_cast<std::size_t>(capacity))};
        try
        {
            auto result{input.stream_.read(std::as_writable_bytes(std::span{buffer, available}))};
            if (!result)
            {
                input.error_.emplace(std::move(result.error()));
                return AVERROR(EIO);
            }
            switch (result->status_)
            {
            case audio::ReadStatus::Progress:
                input.remaining_ -= result->bytes_;
                return static_cast<int>(result->bytes_);
            case audio::ReadStatus::EndOfStream:
                return AVERROR_EOF;
            case audio::ReadStatus::WouldBlock:
                input.wouldBlock_ = true;
                return AVERROR(EAGAIN);
            }
        }
        catch (...)
        {
            input.callbackFailed_ = true;
        }
        return AVERROR(EIO);
    }
};

void release_io(AVIOContext* context) noexcept
{
    /* FFmpeg can replace the AVIO buffer. Release the current buffer before the context. */
    av_free(context->buffer);
    context->buffer = nullptr;
    avio_context_free(&context);
}

int reject_external_input(AVFormatContext*, AVIOContext**, const char*, int, AVDictionary**) noexcept
{
    return AVERROR(EACCES);
}

void release_format(AVFormatContext* format) noexcept
{
    avformat_close_input(&format);
}

struct OpenFlac
{
    /* en: The input format may still reference AVIO during close; destroy it before the IO buffer.
       zh_CN: 关闭格式上下文期间仍可能引用 AVIO，因此先销毁格式上下文，再释放 IO 缓冲。 */
    std::unique_ptr<AVIOContext, decltype(&release_io)>         io_;
    std::unique_ptr<AVFormatContext, decltype(&release_format)> format_;
};

domain::Result<OpenFlac> open_local_flac(LocalInput& input, bool seekable)
{
    if (auto status{input.status()}; !status)
    {
        return std::unexpected(std::move(status.error()));
    }
    const auto* demuxer{av_find_input_format("flac")};
    if (!demuxer)
    {
        return fail(Unsupported, "audio.flac_demuxer_unavailable");
    }

    constexpr int kBufferSize{4096};
    auto*         buffer{static_cast<std::uint8_t*>(av_malloc(kBufferSize))};
    if (!buffer)
    {
        return fail(DecodeFailed, "audio.flac_allocation_failed");
    }

    std::unique_ptr<AVIOContext, decltype(&release_io)> io{avio_alloc_context(buffer, kBufferSize, 0, &input,
                                                                              &LocalInput::read, nullptr,
                                                                              seekable ? &LocalInput::seek : nullptr),
                                                           &release_io};
    if (!io)
    {
        av_free(buffer);
        return fail(DecodeFailed, "audio.flac_allocation_failed");
    }
    auto* rawFormat{avformat_alloc_context()};
    if (!rawFormat)
    {
        return fail(DecodeFailed, "audio.flac_allocation_failed");
    }
    rawFormat->pb       = io.get();
    rawFormat->flags   |= AVFMT_FLAG_CUSTOM_IO;
    rawFormat->io_open  = &reject_external_input;
    const auto opened{avformat_open_input(&rawFormat, nullptr, demuxer, nullptr)};
    std::unique_ptr<AVFormatContext, decltype(&release_format)> format{rawFormat, &release_format};
    if (auto status{input.status()}; !status)
    {
        return std::unexpected(std::move(status.error()));
    }
    if (opened < 0 || !format)
    {
        return fail(DecodeFailed, "audio.flac_open_failed");
    }
    return OpenFlac{std::move(io), std::move(format)};
}

audio::Status decode_frames(AVFormatContext& format, const AVStream& stream, LocalInput& input, const PcmSink& sink,
                            const FlacPosition& position)
{
    const auto* decoder{avcodec_find_decoder(AV_CODEC_ID_FLAC)};
    if (!decoder)
    {
        return fail(Unsupported, "audio.flac_decoder_unavailable");
    }
    const auto releaseCodec{[](AVCodecContext* context) { avcodec_free_context(&context); }};
    const auto releasePacket{[](AVPacket* packet) { av_packet_free(&packet); }};
    const auto releaseFrame{[](AVFrame* frame) { av_frame_free(&frame); }};
    const std::unique_ptr<AVCodecContext, decltype(releaseCodec)> codec{avcodec_alloc_context3(decoder), releaseCodec};
    const std::unique_ptr<AVPacket, decltype(releasePacket)>      packet{av_packet_alloc(), releasePacket};
    const std::unique_ptr<AVFrame, decltype(releaseFrame)>        frame{av_frame_alloc(), releaseFrame};
    if (!codec || !packet || !frame || avcodec_parameters_to_context(codec.get(), stream.codecpar) < 0)
    {
        return fail(DecodeFailed, "audio.flac_decoder_init_failed");
    }
    /* The FLAC block size is at most 65535 samples per channel. */
    constexpr std::int64_t kMaxFlacBlockSamples{65'535 * 2};
    codec->max_samples     = kMaxFlacBlockSamples;
    codec->err_recognition = AV_EF_CRCCHECK | AV_EF_EXPLODE;
    if (avcodec_open2(codec.get(), decoder, nullptr) < 0)
    {
        return fail(DecodeFailed, "audio.flac_decoder_open_failed");
    }

    /* en: Native FLAC timestamps count samples even when codecpar lacks the rate before the first packet.
     * zh_CN: 原生 FLAC 时间戳按样本计数，读取首包前 codecpar 的采样率可能尚未填充。
     */
    const int  rate{stream.time_base.num == 1 ? stream.time_base.den : 0};
    const auto duration{rate > 0 && stream.duration > 0
                            ? av_rescale_q_rnd(stream.duration, stream.time_base, {1, 1000}, AV_ROUND_UP)
                            : 0};
    const bool bounded{std::in_range<std::uint32_t>(duration) && duration > 0 &&
                       input.stream_.capabilities().seekable_};
    if (bounded && position.onDuration_)
    {
        position.onDuration_(static_cast<std::uint32_t>(duration));
    }
    std::uint64_t targetFrame{};
    if (position.targetMs_ != 0)
    {
        if (!bounded || position.targetMs_ > duration)
        {
            return fail(Unsupported, "audio.flac_seek_unavailable");
        }
        const auto total{static_cast<std::uint64_t>(stream.duration)};
        targetFrame = std::min<std::uint64_t>((std::uint64_t{position.targetMs_} * rate + 999) / 1000, total);
        /* en: Probe the final sample for an EOF seek so truncated input cannot confirm a metadata-only end.
         * zh_CN: 定位曲尾时读取最后一个样本，避免仅凭元数据将截断文件确认为曲终。
         */
        const auto pts{static_cast<std::int64_t>(std::min(targetFrame, total - 1))};
        const auto moved{av_seek_frame(&format, stream.index, pts, AVSEEK_FLAG_BACKWARD)};
        if (auto status{input.status()}; !status)
        {
            return status;
        }
        if (moved < 0)
        {
            return fail(DecodeFailed, "audio.flac_seek_failed");
        }
    }
    /* en: Bound reads until the next audio packet, even when the demuxer returns cover packets first.
     * zh_CN: 读取预算直到下一个音频包才重置，即使解复用器先返回封面包。
     */
    input.remaining_ = kReadBudget;
    std::optional<audio::PcmFormat> pcmFormat{};
    std::uint64_t                   decodedFrames{};
    for (;;)
    {
        if (auto status{input.status()}; !status)
        {
            return status;
        }
        const auto received{avcodec_receive_frame(codec.get(), frame.get())};
        if (received == AVERROR_EOF)
        {
            if (!pcmFormat ||
                (stream.duration > 0 && stream.time_base.num > 0 && stream.time_base.den > 0 &&
                 std::cmp_not_equal(decodedFrames,
                                    av_rescale_q(stream.duration, stream.time_base,
                                                 AVRational{1, static_cast<int>(pcmFormat->sampleRate_)}))))
            {
                return fail(DecodeFailed, "audio.flac_incomplete");
            }
            return {};
        }
        if (received == AVERROR(EAGAIN))
        {
            const auto read{av_read_frame(&format, packet.get())};
            if (auto status{input.status()}; !status)
            {
                return status;
            }
            if (read < 0 && read != AVERROR_EOF)
            {
                return fail(DecodeFailed, "audio.flac_read_failed");
            }
            if (read >= 0 && packet->stream_index != stream.index)
            {
                av_packet_unref(packet.get());
                continue;
            }
            input.remaining_ = kReadBudget;
            const auto sent{avcodec_send_packet(codec.get(), read == AVERROR_EOF ? nullptr : packet.get())};
            av_packet_unref(packet.get());
            if (sent < 0)
            {
                return fail(DecodeFailed, "audio.flac_decode_failed");
            }
            continue;
        }
        if (received < 0)
        {
            return fail(DecodeFailed, "audio.flac_decode_failed");
        }

        constexpr AVChannelLayout kMono   = AV_CHANNEL_LAYOUT_MONO;
        constexpr AVChannelLayout kStereo = AV_CHANNEL_LAYOUT_STEREO;
        const bool                mono{av_channel_layout_compare(&frame->ch_layout, &kMono) == 0};
        /* shortcut: emit native S16 mono/stereo blocks until the output resampler is wired. */
        if (frame->format != AV_SAMPLE_FMT_S16 || frame->sample_rate <= 0 || frame->nb_samples <= 0 ||
            !frame->data[0] || (!mono && av_channel_layout_compare(&frame->ch_layout, &kStereo) != 0))
        {
            return fail(Unsupported, "audio.flac_pcm_format_unsupported");
        }
        const audio::PcmFormat pcm{.sampleRate_ = static_cast<std::uint32_t>(frame->sample_rate),
                                   .layout_     = mono ? audio::ChannelLayout::Mono : audio::ChannelLayout::Stereo,
                                   .sampleType_ = audio::SampleType::Signed16};
        if (pcmFormat && *pcmFormat != pcm)
        {
            return fail(DecodeFailed, "audio.flac_pcm_format_changed");
        }
        if (position.targetMs_ != 0)
        {
            const auto first{frame->pts};
            if (frame->sample_rate != rate || first < 0 ||
                (pcmFormat ? std::cmp_not_equal(first, decodedFrames) : std::cmp_greater(first, targetFrame)))
            {
                return fail(DecodeFailed, "audio.flac_seek_unconfirmed");
            }
            decodedFrames = static_cast<std::uint64_t>(first);
        }
        pcmFormat = pcm;
        const auto count{static_cast<std::size_t>(frame->nb_samples)};
        const auto bytes{std::as_bytes(std::span{frame->data[0], count * pcm.bytes_per_frame()})};
        if (auto status{input.status()}; !status)
        {
            return status;
        }
        const auto skip{static_cast<std::size_t>(
            targetFrame > decodedFrames ? std::min<std::uint64_t>(count, targetFrame - decodedFrames) : 0)};
        if (skip < count)
        {
            if (auto status{sink(pcm, {bytes.subspan(skip * pcm.bytes_per_frame()), count - skip})}; !status)
            {
                return status;
            }
        }
        decodedFrames += count;
        av_frame_unref(frame.get());
    }
}

} /* namespace */

core::audio::Status decode_local_flac(core::audio::IByteStream&              stream,
                                      const core::domain::CancellationToken& cancellation, const PcmSink& sink,
                                      core::domain::SteadyTimePoint deadline, FlacPosition position)
{
    const auto capabilities{stream.capabilities()};
    if (!sink || !capabilities.readable_ || !capabilities.finite_)
    {
        return fail(InvalidArgument, "audio.local_input_invalid");
    }
    LocalInput input{.stream_ = stream, .cancellation_ = cancellation, .deadline_ = deadline, .error_ = {}};
    auto       opened{open_local_flac(input, position.targetMs_ != 0 && capabilities.seekable_)};
    if (!opened)
        return std::unexpected(std::move(opened.error()));
    const auto& format{opened->format_};
    /* en: Native FLAC has one audio stream. FFmpeg exposes embedded cover art as attached video streams.
     * zh_CN: 原生 FLAC 只有一条音频流；FFmpeg 将内嵌封面表示为附带图片的视频流。
     */
    const AVStream* audioStream{};
    for (const auto* candidate : std::span{format->streams, format->nb_streams})
    {
        if (candidate->codecpar->codec_type == AVMEDIA_TYPE_VIDEO &&
            (candidate->disposition & AV_DISPOSITION_ATTACHED_PIC) != 0)
        {
            continue;
        }
        if (audioStream || candidate->codecpar->codec_type != AVMEDIA_TYPE_AUDIO ||
            candidate->codecpar->codec_id != AV_CODEC_ID_FLAC)
        {
            return fail(DecodeFailed, "audio.flac_open_failed");
        }
        audioStream = candidate;
    }
    if (!audioStream)
    {
        return fail(DecodeFailed, "audio.flac_open_failed");
    }
    return decode_frames(*format, *audioStream, input, sink, position);
}

namespace
{
std::string import_field(std::string_view text)
{
    constexpr std::size_t kMaxBytes{1024};
    if (text.empty() || text.size() > kMaxBytes)
        return {};
    const auto* cursor{reinterpret_cast<const std::uint8_t*>(text.data())};
    const auto* end{cursor + text.size()};
    while (cursor < end)
    {
        std::int32_t code{};
        if (av_utf8_decode(&code, &cursor, end, 0) < 0 || code < 32 || code == 127)
            return {};
    }
    const auto first{text.find_first_not_of(' ')};
    return first == text.npos ? std::string{} : std::string{text.substr(first, text.find_last_not_of(' ') - first + 1)};
}
} /* namespace */

domain::Result<LocalFlacMetadata> read_local_flac_metadata(audio::IByteStream&             stream,
                                                           const domain::OperationContext& context)
{
    const auto capabilities{stream.capabilities()};
    if (!capabilities.readable_ || !capabilities.finite_)
        return fail(InvalidArgument, "audio.local_input_invalid");
    LocalInput input{
        .stream_ = stream, .cancellation_ = context.cancellation_, .deadline_ = context.deadline_, .error_ = {}};
    auto opened{open_local_flac(input, false)};
    if (!opened)
        return std::unexpected(std::move(opened.error()));
    const auto        tag{[&](const char* name) -> std::string_view {
        const auto* entry{av_dict_get(opened->format_->metadata, name, nullptr, 0)};
        return entry ? std::string_view{entry->value} : std::string_view{};
    }};
    LocalFlacMetadata fields{.title_ = import_field(tag("TITLE")), .album_ = import_field(tag("ALBUM"))};
    /* en: FFmpeg joins repeated Vorbis ARTIST comments with semicolons. Keep the resulting display order.
     * zh_CN: FFmpeg 将重复的 Vorbis ARTIST 注释以分号拼接，按所得显示顺序保留。 */
    constexpr std::size_t kMaxArtists{32};
    for (const auto part : tag("ARTIST") | std::views::split(';'))
    {
        if (auto artist{import_field(std::string_view{part})}; !artist.empty())
            fields.artists_.push_back(std::move(artist));
        if (fields.artists_.size() == kMaxArtists)
            break;
    }
    if (auto status{input.status()}; !status)
        return std::unexpected(std::move(status.error()));
    return fields;
}

domain::Result<std::string> read_local_flac_lyrics(audio::IByteStream& stream, const domain::OperationContext& context,
                                                   std::size_t maxBytes)
{
    const auto capabilities{stream.capabilities()};
    if (!capabilities.readable_ || !capabilities.finite_)
        return fail(InvalidArgument, "audio.local_input_invalid");
    LocalInput input{
        .stream_ = stream, .cancellation_ = context.cancellation_, .deadline_ = context.deadline_, .error_ = {}};
    /* en: Opening the forced FLAC demuxer reads metadata via custom AVIO only. Do not probe or decode audio.
       zh_CN: 仅经自定义 AVIO 打开指定的 FLAC 解复用器读取元数据；不探测其他格式，不解码音频。 */
    auto opened{open_local_flac(input, false)};
    if (!opened)
        return std::unexpected(std::move(opened.error()));
    for (const auto* key : {"LYRICS", "UNSYNCEDLYRICS"})
    {
        if (const auto* tag{av_dict_get(opened->format_->metadata, key, nullptr, 0)}; tag && *tag->value)
        {
            const std::string_view text{tag->value};
            if (text.size() > maxBytes)
                return fail(InvalidArgument, "lyrics.limit");
            return std::string{text};
        }
    }
    return fail(NotFound, "lyrics.embedded_missing");
}

} /* namespace tone_ferry::platform::ffmpeg */
