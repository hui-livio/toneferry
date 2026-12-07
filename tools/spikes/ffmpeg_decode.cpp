extern "C"
{
#include <libavcodec/avcodec.h>
#include <libavutil/channel_layout.h>
#include <libavutil/samplefmt.h>
}

#include <array>
#include <cstdint>
#include <cstdlib>
#include <cstring>
#include <iostream>
#include <memory>

namespace
{

template <typename T, void (*Release)(T**)> struct AvDeleter
{
    void operator()(T* value) const noexcept
    {
        Release(&value);
    }
};

int fail(const char* message)
{
    std::cerr << message << '\n';
    return EXIT_FAILURE;
}

}  // namespace

int main()
{
    const auto* decoder = avcodec_find_decoder(AV_CODEC_ID_PCM_MULAW);
    if (decoder == nullptr)
    {
        return fail("FFmpeg mu-law decoder is unavailable");
    }

    const std::unique_ptr<AVCodecContext, AvDeleter<AVCodecContext, avcodec_free_context>> codec{
        avcodec_alloc_context3(decoder)};
    const std::unique_ptr<AVPacket, AvDeleter<AVPacket, av_packet_free>> packet{av_packet_alloc()};
    const std::unique_ptr<AVFrame, AvDeleter<AVFrame, av_frame_free>>    frame{av_frame_alloc()};
    if (!codec || !packet || !frame)
    {
        return fail("Cannot allocate FFmpeg decode objects");
    }

    constexpr int kSampleRate = 8000;
    codec->sample_rate        = kSampleRate;
    av_channel_layout_default(&codec->ch_layout, 1);
    if (avcodec_open2(codec.get(), decoder, nullptr) < 0)
    {
        return fail("Cannot open the FFmpeg decoder");
    }

    // 固定的内存样例：一个静音样本和两个相反极性的峰值。不访问文件或网络。
    // Fixed in-memory fixture: silence and opposite polarity peaks, with no file or network I/O.
    constexpr std::array<std::uint8_t, 3>               kEncoded{0xff, 0x80, 0x00};
    constexpr std::array<std::int16_t, kEncoded.size()> kExpected{0, 32124, -32124};
    if (av_new_packet(packet.get(), static_cast<int>(kEncoded.size())) < 0)
    {
        return fail("Cannot allocate the FFmpeg input packet");
    }
    std::memcpy(packet->data, kEncoded.data(), kEncoded.size());
    if (avcodec_send_packet(codec.get(), packet.get()) < 0 || avcodec_receive_frame(codec.get(), frame.get()) < 0)
    {
        return fail("FFmpeg rejected the in-memory fixture");
    }

    if (frame->format != AV_SAMPLE_FMT_S16 || frame->ch_layout.nb_channels != 1 || frame->sample_rate != kSampleRate ||
        frame->nb_samples != static_cast<int>(kExpected.size()) || frame->data[0] == nullptr)
    {
        return fail("FFmpeg returned an unexpected PCM format");
    }
    std::array<std::int16_t, kExpected.size()> samples{};
    std::memcpy(samples.data(), frame->data[0], sizeof(samples));
    if (samples != kExpected)
    {
        return fail("FFmpeg returned unexpected PCM sample values");
    }

    std::cout << "FFmpeg decoded " << frame->nb_samples << " mono S16 samples at " << frame->sample_rate << " Hz\n";
    return EXIT_SUCCESS;
}
