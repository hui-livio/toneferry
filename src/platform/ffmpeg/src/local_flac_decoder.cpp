#include <cerrno>

extern "C"
{
#include <libavcodec/avcodec.h>
#include <libavformat/avformat.h>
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

audio::Status decode_frames(AVFormatContext& format, const AVStream& stream, LocalInput& input, const PcmSink& sink)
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
            /* Header and packet reads can buffer input while searching for valid FLAC frames. */
            input.remaining_ = kReadBudget;
            const auto read{av_read_frame(&format, packet.get())};
            if (auto status{input.status()}; !status)
            {
                return status;
            }
            if (read < 0 && read != AVERROR_EOF)
            {
                return fail(DecodeFailed, "audio.flac_read_failed");
            }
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
        pcmFormat = pcm;
        const auto count{static_cast<std::size_t>(frame->nb_samples)};
        const auto bytes{std::as_bytes(std::span{frame->data[0], count * pcm.bytes_per_frame()})};
        if (auto status{input.status()}; !status)
        {
            return status;
        }
        if (auto status{sink(pcm, audio::PcmView{.bytes_ = bytes, .frameCount_ = count})}; !status)
        {
            return status;
        }
        decodedFrames += count;
        av_frame_unref(frame.get());
    }
}

} /* namespace */

core::audio::Status decode_local_flac(core::audio::IByteStream&              stream,
                                      const core::domain::CancellationToken& cancellation, const PcmSink& sink,
                                      core::domain::SteadyTimePoint deadline)
{
    const auto capabilities{stream.capabilities()};
    if (!sink || !capabilities.readable_ || !capabilities.finite_)
    {
        return fail(InvalidArgument, "audio.local_input_invalid");
    }
    LocalInput input{.stream_ = stream, .cancellation_ = cancellation, .deadline_ = deadline, .error_ = {}};
    if (auto status{input.status()}; !status)
    {
        return status;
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
    /* shortcut: sequential AVIO is sufficient for FLAC decoding, add time seeking with playback controls. */
    const std::unique_ptr<AVIOContext, decltype(&release_io)> io{
        avio_alloc_context(buffer, kBufferSize, 0, &input, &LocalInput::read, nullptr, nullptr), &release_io};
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
    const auto closeFormat{[](AVFormatContext* format) { avformat_close_input(&format); }};
    const std::unique_ptr<AVFormatContext, decltype(closeFormat)> format{rawFormat, closeFormat};
    if (auto status{input.status()}; !status)
    {
        return status;
    }
    if (opened < 0 || !format || format->nb_streams != 1 || format->streams[0]->codecpar->codec_id != AV_CODEC_ID_FLAC)
    {
        return fail(DecodeFailed, "audio.flac_open_failed");
    }
    return decode_frames(*format, *format->streams[0], input, sink);
}

} /* namespace tone_ferry::platform::ffmpeg */
