/* Keep the C++ wrapper outside FFmpeg's C linkage block. */
#include <cerrno>

extern "C"
{
#include <libavcodec/avcodec.h>
#include <libavformat/avformat.h>
#include <libavutil/mem.h>
}

import std;
import ToneFerry.Core.Audio;
import ToneFerry.Core.Audio.SampleDecoder;
import ToneFerry.Core.Domain;

namespace tone_ferry::core::audio
{
namespace
{

constexpr std::array  kFlacMagic       = {std::byte{'f'}, std::byte{'L'}, std::byte{'a'}, std::byte{'C'}};
constexpr auto        kFrameSize       = DecodedSample::kFormat.bytes_per_frame();
constexpr auto        kSampleRate      = static_cast<int>(DecodedSample::kFormat.sampleRate_);
constexpr std::size_t kMaxEncodedBytes = 1'048'576;
constexpr std::size_t kMaxFrames       = 5 * std::size_t{DecodedSample::kFormat.sampleRate_};

struct MemoryInput
{
    std::span<const std::byte> remaining_;
};

int read_sample(void* opaque, std::uint8_t* buffer, int requested) noexcept
{
    auto& input = *static_cast<MemoryInput*>(opaque);
    if (input.remaining_.empty())
    {
        return AVERROR_EOF;
    }
    if (requested <= 0)
    {
        return AVERROR(EINVAL);
    }
    const auto count = std::min(input.remaining_.size(), static_cast<std::size_t>(requested));
    std::memcpy(buffer, input.remaining_.data(), count);
    input.remaining_ = input.remaining_.subspan(count);
    return static_cast<int>(count);
}

int reject_external_input(AVFormatContext* /*format*/, AVIOContext** /*io*/, const char* /*url*/, int /*flags*/,
                          AVDictionary** /*options*/) noexcept
{
    return AVERROR(EACCES);
}

std::unexpected<domain::ServiceError> decode_failure(std::string key)
{
    return std::unexpected(domain::ServiceError{
        .code_ = domain::ErrorCode::DecodeFailed, .messageKey_ = std::move(key), .safeDetails_ = {}});
}

void release_io(AVIOContext* context) noexcept
{
    // FFmpeg 可能替换缓冲区，应释放 AVIO 当前持有的指针。
    // FFmpeg may replace the buffer; free the pointer currently held by AVIO.
    av_free(context->buffer);
    context->buffer = nullptr;
    avio_context_free(&context);
}

using SampleIo = std::unique_ptr<AVIOContext, decltype(&release_io)>;

SampleIo make_sample_io(MemoryInput& input)
{
    constexpr int kBufferSize = 4096;
    auto*         buffer      = static_cast<std::uint8_t*>(av_malloc(kBufferSize));
    SampleIo      context(nullptr, release_io);
    if (buffer != nullptr)
    {
        context.reset(avio_alloc_context(buffer, kBufferSize, 0, &input, read_sample, nullptr, nullptr));
        if (!context)
        {
            av_free(buffer);
        }
    }
    return context;
}

void close_format(AVFormatContext* format) noexcept
{
    avformat_close_input(&format);
}

using SampleFormat = std::unique_ptr<AVFormatContext, decltype(&close_format)>;

SampleFormat open_sample_format(AVIOContext& input, const AVInputFormat& demuxer)
{
    // 固定 demuxer，只经内存 AVIO 读取，并拒绝一切额外 I/O。
    // Pin the demuxer, read only from memory AVIO, and reject any secondary I/O.
    auto* format = avformat_alloc_context();
    if (format == nullptr)
    {
        return {nullptr, close_format};
    }
    format->pb = &input;
    // 指定 pb 后，avformat_open_input 会标记为自定义 I/O。
    // Supplying pb makes avformat_open_input mark it as custom I/O.
    format->io_open = reject_external_input;
    if (avformat_open_input(&format, nullptr, &demuxer, nullptr) < 0)
    {
        return {nullptr, close_format};
    }
    return {format, close_format};
}

constexpr AVChannelLayout kStereo = AV_CHANNEL_LAYOUT_STEREO;

bool sample_layout(const AVChannelLayout& layout, int rate)
{
    return rate == kSampleRate && av_channel_layout_compare(&layout, &kStereo) == 0;
}

domain::Result<DecodedSample> decode_sample_frames(AVFormatContext& format, int streamIndex, const AVCodec& decoder,
                                                   std::size_t expectedFrames)
{
    const auto releaseCodec  = [](AVCodecContext* context) { avcodec_free_context(&context); };
    const auto releasePacket = [](AVPacket* packet) { av_packet_free(&packet); };
    const auto releaseFrame  = [](AVFrame* frame) { av_frame_free(&frame); };
    const std::unique_ptr<AVCodecContext, decltype(releaseCodec)> codec(avcodec_alloc_context3(&decoder), releaseCodec);
    const std::unique_ptr<AVPacket, decltype(releasePacket)>      packet(av_packet_alloc(), releasePacket);
    const std::unique_ptr<AVFrame, decltype(releaseFrame)>        frame(av_frame_alloc(), releaseFrame);
    if (!codec || !packet || !frame)
    {
        return decode_failure("sample.allocation_failed");
    }
    if (avcodec_parameters_to_context(codec.get(), format.streams[streamIndex]->codecpar) < 0)
    {
        return decode_failure("sample.unexpected_format");
    }
    codec->max_samples     = static_cast<std::int64_t>(kMaxFrames * 2);
    codec->err_recognition = AV_EF_CRCCHECK | AV_EF_EXPLODE;
    if (avcodec_open2(codec.get(), &decoder, nullptr) < 0)
    {
        return decode_failure("sample.decoder_open_failed");
    }

    DecodedSample result;
    const auto    required = expectedFrames * kFrameSize;
    result.pcm_.reserve(required);
    const auto drain = [&] {
        // 每次发送后取完可用帧；最后发送空包取出解码器内的延迟帧。
        // Drain all available frames after each packet, then flush with a null packet at EOF.
        for (;;)
        {
            const auto status = avcodec_receive_frame(codec.get(), frame.get());
            if (status < 0)
            {
                return status;
            }
            if (frame->format != AV_SAMPLE_FMT_S16 || !sample_layout(frame->ch_layout, frame->sample_rate) ||
                frame->data[0] == nullptr || frame->nb_samples <= 0 ||
                static_cast<std::size_t>(frame->nb_samples) > (required - result.pcm_.size()) / kFrameSize)
            {
                return AVERROR_INVALIDDATA;
            }
            const auto  bytes = static_cast<std::size_t>(frame->nb_samples) * kFrameSize;
            const auto* first = reinterpret_cast<const std::byte*>(frame->data[0]);
            result.pcm_.insert(result.pcm_.end(), first, first + bytes);
            av_frame_unref(frame.get());
        }
    };
    int readResult = 0;
    while ((readResult = av_read_frame(&format, packet.get())) >= 0)
    {
        if (packet->stream_index == streamIndex &&
            (avcodec_send_packet(codec.get(), packet.get()) < 0 || drain() != AVERROR(EAGAIN)))
        {
            return decode_failure("sample.decode_failed");
        }
        av_packet_unref(packet.get());
    }
    if (readResult != AVERROR_EOF || avcodec_send_packet(codec.get(), nullptr) < 0 || drain() != AVERROR_EOF ||
        result.pcm_.size() != required)
    {
        return decode_failure("sample.incomplete");
    }
    return result;
}

}  // namespace

domain::Result<DecodedSample> decode_bundled_sample(std::span<const std::byte> encoded)
{
    if (encoded.size() <= kFlacMagic.size() || encoded.size() > kMaxEncodedBytes ||
        !std::ranges::equal(encoded.first(kFlacMagic.size()), kFlacMagic))
    {
        return decode_failure("sample.invalid_input");
    }
    const auto* demuxer = av_find_input_format("flac");
    const auto* decoder = avcodec_find_decoder(AV_CODEC_ID_FLAC);
    if (demuxer == nullptr || decoder == nullptr)
    {
        return decode_failure("sample.flac_unavailable");
    }
    MemoryInput input{.remaining_ = encoded};
    const auto  inputIo = make_sample_io(input);
    if (!inputIo)
    {
        return decode_failure("sample.allocation_failed");
    }
    const auto format = open_sample_format(*inputIo, *demuxer);
    if (!format)
    {
        return decode_failure("sample.open_failed");
    }
    // 随包 FLAC 只含一个音频流；直接用 STREAMINFO 时长作上限，不预解码探测。
    // The bundled FLAC has one audio stream; use its STREAMINFO duration without a probe decode.
    constexpr int kStreamIndex = 0;
    if (format->nb_streams != 1 || format->streams[kStreamIndex]->codecpar->codec_id != AV_CODEC_ID_FLAC)
    {
        return decode_failure("sample.unexpected_stream");
    }
    const auto& stream = *format->streams[kStreamIndex];
    if (stream.time_base.num <= 0 || stream.time_base.den <= 0 || stream.duration <= 0)
    {
        return decode_failure("sample.invalid_duration");
    }
    const auto expectedFrames = av_rescale_q(stream.duration, stream.time_base, AVRational{1, kSampleRate});
    if (expectedFrames <= 0 || expectedFrames > static_cast<std::int64_t>(kMaxFrames))
    {
        return decode_failure("sample.invalid_duration");
    }
    return decode_sample_frames(*format, kStreamIndex, *decoder, static_cast<std::size_t>(expectedFrames));
}

}  // namespace tone_ferry::core::audio
