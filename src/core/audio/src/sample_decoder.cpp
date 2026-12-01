#include "toneferry/core/audio/sample_decoder.hpp"

extern "C" {
#include <libavcodec/avcodec.h>
#include <libavformat/avformat.h>
#include <libavutil/mem.h>
}

#include <algorithm>
#include <array>
#include <cerrno>
#include <cstdint>
#include <cstring>
#include <memory>
#include <string>
#include <utility>

namespace toneferry::core::audio {
namespace {

constexpr std::array  flacMagic       = {std::byte{'f'}, std::byte{'L'}, std::byte{'a'}, std::byte{'C'}};
constexpr auto        frameSize       = DecodedSample::format.bytesPerFrame();
constexpr auto        sampleRate      = static_cast<int>(DecodedSample::format.sampleRate);
constexpr std::size_t maxEncodedBytes = 1'048'576;
constexpr std::size_t maxFrames       = 5 * std::size_t{DecodedSample::format.sampleRate};

struct MemoryInput {
    std::span<const std::byte> remaining;
};

int readSample(void* opaque, std::uint8_t* buffer, int requested) noexcept {
    auto& input = *static_cast<MemoryInput*>(opaque);
    if (input.remaining.empty()) {
        return AVERROR_EOF;
    }
    if (requested <= 0) {
        return AVERROR(EINVAL);
    }
    const auto count = std::min(input.remaining.size(), static_cast<std::size_t>(requested));
    std::memcpy(buffer, input.remaining.data(), count);
    input.remaining = input.remaining.subspan(count);
    return static_cast<int>(count);
}

int rejectExternalInput(AVFormatContext* /*format*/, AVIOContext** /*io*/, const char* /*url*/, int /*flags*/,
                        AVDictionary** /*options*/) noexcept {
    return AVERROR(EACCES);
}

std::unexpected<domain::ServiceError> decodeFailure(std::string key) {
    return std::unexpected(
        domain::ServiceError{.code = domain::ErrorCode::DecodeFailed, .messageKey = std::move(key), .safeDetails = {}});
}

void releaseIo(AVIOContext* context) noexcept {
    // FFmpeg 可能替换缓冲区，应释放 AVIO 当前持有的指针。
    // FFmpeg may replace the buffer; free the pointer currently held by AVIO.
    av_free(context->buffer);
    context->buffer = nullptr;
    avio_context_free(&context);
}

using SampleIo = std::unique_ptr<AVIOContext, decltype(&releaseIo)>;

SampleIo makeSampleIo(MemoryInput& input) {
    constexpr int bufferSize = 4096;
    auto*         buffer     = static_cast<std::uint8_t*>(av_malloc(bufferSize));
    SampleIo      context(nullptr, releaseIo);
    if (buffer != nullptr) {
        context.reset(avio_alloc_context(buffer, bufferSize, 0, &input, readSample, nullptr, nullptr));
        if (!context) {
            av_free(buffer);
        }
    }
    return context;
}

void closeFormat(AVFormatContext* format) noexcept { avformat_close_input(&format); }
using SampleFormat = std::unique_ptr<AVFormatContext, decltype(&closeFormat)>;

SampleFormat openSampleFormat(AVIOContext& input, const AVInputFormat& demuxer) {
    // 固定 demuxer，只经内存 AVIO 读取，并拒绝一切额外 I/O。
    // Pin the demuxer, read only from memory AVIO, and reject any secondary I/O.
    auto* format = avformat_alloc_context();
    if (format == nullptr) {
        return {nullptr, closeFormat};
    }
    format->pb = &input;
    // 指定 pb 后，avformat_open_input 会标记为自定义 I/O。
    // Supplying pb makes avformat_open_input mark it as custom I/O.
    format->io_open = rejectExternalInput;
    if (avformat_open_input(&format, nullptr, &demuxer, nullptr) < 0) {
        return {nullptr, closeFormat};
    }
    return {format, closeFormat};
}

constexpr AVChannelLayout stereo = AV_CHANNEL_LAYOUT_STEREO;

bool sampleLayout(const AVChannelLayout& layout, int rate) {
    return rate == sampleRate && av_channel_layout_compare(&layout, &stereo) == 0;
}

domain::Result<DecodedSample> decodeSampleFrames(AVFormatContext& format, int streamIndex, const AVCodec& decoder,
                                                 std::size_t expectedFrames) {
    const auto releaseCodec  = [](AVCodecContext* context) { avcodec_free_context(&context); };
    const auto releasePacket = [](AVPacket* packet) { av_packet_free(&packet); };
    const auto releaseFrame  = [](AVFrame* frame) { av_frame_free(&frame); };
    const std::unique_ptr<AVCodecContext, decltype(releaseCodec)> codec(avcodec_alloc_context3(&decoder), releaseCodec);
    const std::unique_ptr<AVPacket, decltype(releasePacket)>      packet(av_packet_alloc(), releasePacket);
    const std::unique_ptr<AVFrame, decltype(releaseFrame)>        frame(av_frame_alloc(), releaseFrame);
    if (!codec || !packet || !frame) {
        return decodeFailure("sample.allocation_failed");
    }
    if (avcodec_parameters_to_context(codec.get(), format.streams[streamIndex]->codecpar) < 0) {
        return decodeFailure("sample.unexpected_format");
    }
    codec->max_samples     = static_cast<std::int64_t>(maxFrames * 2);
    codec->err_recognition = AV_EF_CRCCHECK | AV_EF_EXPLODE;
    if (avcodec_open2(codec.get(), &decoder, nullptr) < 0) {
        return decodeFailure("sample.decoder_open_failed");
    }

    DecodedSample result;
    const auto    required = expectedFrames * frameSize;
    result.pcm.reserve(required);
    const auto drain = [&] {
        // 每次发送后取完可用帧；最后发送空包取出解码器内的延迟帧。
        // Drain all available frames after each packet, then flush with a null packet at EOF.
        for (;;) {
            const auto status = avcodec_receive_frame(codec.get(), frame.get());
            if (status < 0) {
                return status;
            }
            if (frame->format != AV_SAMPLE_FMT_S16 || !sampleLayout(frame->ch_layout, frame->sample_rate) ||
                frame->data[0] == nullptr || frame->nb_samples <= 0 ||
                static_cast<std::size_t>(frame->nb_samples) > (required - result.pcm.size()) / frameSize) {
                return AVERROR_INVALIDDATA;
            }
            const auto  bytes = static_cast<std::size_t>(frame->nb_samples) * frameSize;
            const auto* first = reinterpret_cast<const std::byte*>(frame->data[0]);
            result.pcm.insert(result.pcm.end(), first, first + bytes);
            av_frame_unref(frame.get());
        }
    };
    int readResult = 0;
    while ((readResult = av_read_frame(&format, packet.get())) >= 0) {
        if (packet->stream_index == streamIndex &&
            (avcodec_send_packet(codec.get(), packet.get()) < 0 || drain() != AVERROR(EAGAIN))) {
            return decodeFailure("sample.decode_failed");
        }
        av_packet_unref(packet.get());
    }
    if (readResult != AVERROR_EOF || avcodec_send_packet(codec.get(), nullptr) < 0 || drain() != AVERROR_EOF ||
        result.pcm.size() != required) {
        return decodeFailure("sample.incomplete");
    }
    return result;
}

}  // namespace

domain::Result<DecodedSample> decodeBundledSample(std::span<const std::byte> encoded) {
    if (encoded.size() <= flacMagic.size() || encoded.size() > maxEncodedBytes ||
        !std::ranges::equal(encoded.first(flacMagic.size()), flacMagic)) {
        return decodeFailure("sample.invalid_input");
    }
    const auto* demuxer = av_find_input_format("flac");
    const auto* decoder = avcodec_find_decoder(AV_CODEC_ID_FLAC);
    if (demuxer == nullptr || decoder == nullptr) {
        return decodeFailure("sample.flac_unavailable");
    }
    MemoryInput input{.remaining = encoded};
    const auto  inputIo = makeSampleIo(input);
    if (!inputIo) {
        return decodeFailure("sample.allocation_failed");
    }
    const auto format = openSampleFormat(*inputIo, *demuxer);
    if (!format) {
        return decodeFailure("sample.open_failed");
    }
    // 随包 FLAC 只含一个音频流；直接用 STREAMINFO 时长作上限，不预解码探测。
    // The bundled FLAC has one audio stream; use its STREAMINFO duration without a probe decode.
    constexpr int streamIndex = 0;
    if (format->nb_streams != 1 || format->streams[streamIndex]->codecpar->codec_id != AV_CODEC_ID_FLAC) {
        return decodeFailure("sample.unexpected_stream");
    }
    const auto& stream = *format->streams[streamIndex];
    if (stream.time_base.num <= 0 || stream.time_base.den <= 0 || stream.duration <= 0) {
        return decodeFailure("sample.invalid_duration");
    }
    const auto expectedFrames = av_rescale_q(stream.duration, stream.time_base, AVRational{1, sampleRate});
    if (expectedFrames <= 0 || expectedFrames > static_cast<std::int64_t>(maxFrames)) {
        return decodeFailure("sample.invalid_duration");
    }
    return decodeSampleFrames(*format, streamIndex, *decoder, static_cast<std::size_t>(expectedFrames));
}

}  // namespace toneferry::core::audio
