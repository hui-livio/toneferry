#include <pipewire/pipewire.h>
#include <spa/param/audio/format-utils.h>

#include <algorithm>
#include <array>
#include <cstdint>
#include <cstdio>
#include <cstdlib>
#include <cstring>
#include <memory>

namespace
{
struct Probe
{
    pw_main_loop* loop{};
    pw_stream*    stream{};
    unsigned      blocks{};
    bool          drained{};
    bool          continuous{};
};

void process(void* data) noexcept
{
    auto& probe{*static_cast<Probe*>(data)};
    auto* buffer{pw_stream_dequeue_buffer(probe.stream)};
    if (!buffer)
        return;
    /* en: One interleaved S16 stereo frame occupies four bytes. Only publish complete frames.
       zh_CN: 交错 S16 双声道每帧占四字节，只提交完整帧。 */
    constexpr unsigned kStride{4};
    if (!buffer->buffer || !buffer->buffer->n_datas)
    {
        pw_stream_return_buffer(probe.stream, buffer);
        pw_main_loop_quit(probe.loop);
        return;
    }
    auto&      plane{buffer->buffer->datas[0]};
    const auto frames{std::min<std::uint64_t>(plane.maxsize / kStride, buffer->requested ? buffer->requested : 256)};
    if (!plane.data || !frames || !plane.chunk)
    {
        pw_stream_return_buffer(probe.stream, buffer);
        pw_main_loop_quit(probe.loop);
        return;
    }
    std::memset(plane.data, 0, frames * kStride);
    plane.chunk->offset = 0;
    plane.chunk->size   = frames * kStride;
    plane.chunk->stride = kStride;
    buffer->size        = frames;
    if (pw_stream_queue_buffer(probe.stream, buffer) < 0)
    {
        pw_main_loop_quit(probe.loop);
        return;
    }
    if (++probe.blocks != 8)
        return;
    if (probe.continuous)
        std::fputs("ready for removal\n", stderr);
    else if (pw_stream_flush(probe.stream, true) < 0)
        pw_main_loop_quit(probe.loop);
}

void drained(void* data) noexcept
{
    auto& probe{*static_cast<Probe*>(data)};
    probe.drained = true;
    pw_main_loop_quit(probe.loop);
}
} /* namespace */

int main(int argc, char** argv)
{
    if (!std::getenv("TONEFERRY_TEST_PIPEWIRE_SOCKET") || argc > 2 ||
        (argc == 2 && std::strcmp(argv[1], "--missing") != 0 && std::strcmp(argv[1], "--continuous") != 0))
        return 2;
    pw_init(nullptr, nullptr);
    const std::unique_ptr<pw_main_loop, decltype(&pw_main_loop_destroy)> loop{pw_main_loop_new(nullptr),
                                                                              pw_main_loop_destroy};
    if (!loop)
        return 1;
    Probe probe{loop.get()};
    probe.continuous = argc == 2 && std::strcmp(argv[1], "--continuous") == 0;
    pw_stream_events events{};
    events.version       = PW_VERSION_STREAM_EVENTS;
    events.state_changed = [](void* data, pw_stream_state, pw_stream_state state, const char* error) noexcept {
        if (state == PW_STREAM_STATE_ERROR)
        {
            auto& probe{*static_cast<Probe*>(data)};
            std::fprintf(stderr, "submitted=%u error=%s\n", probe.blocks, error ? error : "unknown");
            pw_main_loop_quit(probe.loop);
        }
    };
    events.process = process;
    events.drained = drained;
    /* en: Keep callbacks on the main loop. Target only the CI sink and prohibit fallback.
       zh_CN: 回调限定在主循环，只指定 CI 虚拟输出并禁止回退。 */
    auto* props{pw_properties_new(PW_KEY_MEDIA_TYPE, "Audio", PW_KEY_MEDIA_CATEGORY, "Playback", PW_KEY_TARGET_OBJECT,
                                  argc == 2 && !probe.continuous ? "toneferry_missing" : "toneferry_ci",
                                  "node.dont-fallback", "true", "node.dont-reconnect", "true", nullptr)};
    if (!props)
        return 1;
    const std::unique_ptr<pw_stream, decltype(&pw_stream_destroy)> stream{
        pw_stream_new_simple(pw_main_loop_get_loop(loop.get()), "toneferry-probe", props, &events, &probe),
        pw_stream_destroy};
    if (!stream)
        return 1;
    probe.stream = stream.get();
    std::array<std::uint8_t, 1024> storage{};
    spa_pod_builder                builder{};
    spa_pod_builder_init(&builder, storage.data(), storage.size());
    spa_audio_info_raw info{};
    info.format      = SPA_AUDIO_FORMAT_S16;
    info.rate        = 48000;
    info.channels    = 2;
    info.position[0] = SPA_AUDIO_CHANNEL_FL;
    info.position[1] = SPA_AUDIO_CHANNEL_FR;
    const auto*    format{spa_format_audio_raw_build(&builder, SPA_PARAM_EnumFormat, &info)};
    constexpr auto flags{static_cast<pw_stream_flags>(PW_STREAM_FLAG_AUTOCONNECT | PW_STREAM_FLAG_MAP_BUFFERS)};
    if (!format || pw_stream_connect(stream.get(), PW_DIRECTION_OUTPUT, PW_ID_ANY, flags, &format, 1) < 0)
        return 1;
    if (pw_main_loop_run(loop.get()) < 0 || !probe.drained || probe.blocks < 8)
        return 1;
    std::printf("submitted=%u drained=yes\n", probe.blocks);
}
