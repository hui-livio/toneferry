module;

#include <pipewire/pipewire.h>
#include <spa/param/audio/format-utils.h>

module ToneFerry.Platform.Arch.PipeWireAudioOutput;

import std;
import ToneFerry.Core.Audio;
import ToneFerry.Core.Audio.Detail.OutputState;
import ToneFerry.Core.Domain;
import ToneFerry.Platform.Arch.Detail.QtOutputBuffer;

namespace tone_ferry::platform::arch
{
namespace
{
namespace audio  = core::audio;
namespace domain = core::domain;
using audio::detail::OutputState;

auto unavailable()
{
    return audio::detail::error(domain::ErrorCode::AudioDeviceUnavailable, "audio.device_unavailable");
}

class LoopGuard
{
public:
    explicit LoopGuard(pw_thread_loop* loop) : loop_{loop}
    {
        pw_thread_loop_lock(loop_);
    }

    ~LoopGuard()
    {
        pw_thread_loop_unlock(loop_);
    }

    LoopGuard(const LoopGuard&)            = delete;
    LoopGuard& operator=(const LoopGuard&) = delete;

private:
    pw_thread_loop* loop_;
};

template <typename Sample> void scale(std::span<std::byte> bytes, float gain) noexcept
{
    while (!bytes.empty())
    {
        Sample sample{};
        std::memcpy(&sample, bytes.data(), sizeof(sample));
        sample = static_cast<Sample>(sample * gain);
        std::memcpy(bytes.data(), &sample, sizeof(sample));
        bytes = bytes.subspan(sizeof(sample));
    }
}

class PipeWireOutput final : public audio::IAudioOutput
{
public:
    PipeWireOutput()
    {
        pw_init(nullptr, nullptr);
        events_.version       = PW_VERSION_STREAM_EVENTS;
        events_.state_changed = [](void* data, pw_stream_state, pw_stream_state state, const char*) noexcept {
            auto& output{*static_cast<PipeWireOutput*>(data)};
            output.streaming_ = state == PW_STREAM_STATE_STREAMING;
            if (state == PW_STREAM_STATE_ERROR || state == PW_STREAM_STATE_UNCONNECTED)
                output.lost_.store(true);
            pw_thread_loop_signal(output.loop_.get(), false);
        };
        events_.process = [](void* data) noexcept { static_cast<PipeWireOutput*>(data)->process(); };
    }

    ~PipeWireOutput() override
    {
        close();
        pw_deinit();
    }

    audio::DeviceList enumerate_devices() const override
    {
        return {};
    }

    audio::OptionalDevice default_device() const override
    {
        return {};
    }

    domain::Result<audio::PcmFormat> open(audio::DeviceSelection selection, audio::PcmFormat requested) override
    {
        if (state_.is_open())
            return OutputState::invalid_state();
        if (selection.mode_ == audio::DeviceRouteMode::Fixed)
            return audio::detail::error(domain::ErrorCode::Unsupported, "audio.fixed_route_unsupported");
        if (selection.mode_ != audio::DeviceRouteMode::FollowSystemDefault)
            return audio::detail::error(domain::ErrorCode::InvalidArgument, "audio.invalid_route_mode");
        if (!std::in_range<int>(requested.sampleRate_))
            return audio::detail::error(domain::ErrorCode::InvalidArgument, "audio.invalid_pcm_format");
        auto result{state_.open(requested)};
        if (!result)
            return result;
        loop_.reset(pw_thread_loop_new("toneferry-output", nullptr));
        if (!loop_ || !(started_ = pw_thread_loop_start(loop_.get()) >= 0) || !connect_stream(requested))
        {
            close();
            return unavailable();
        }
        return result;
    }

    audio::Status start() override
    {
        if (lost_.load())
            return unavailable();
        if (!state_.is_open() || state_.is_running())
            return OutputState::invalid_state();
        constexpr std::size_t kBufferFrames{8192};
        LoopGuard             guard{loop_.get()};
        if (!buffer_)
            buffer_.emplace(state_.format(), kBufferFrames);
        if (pw_stream_set_active(stream_.get(), true) < 0 || lost_.load())
            return unavailable();
        return state_.start();
    }

    audio::WriteResult submit_pcm(audio::PcmView pcm) noexcept override
    {
        /* en: Only Audio changes the buffer lifetime. The SPSC write never takes the loop lock.
           zh_CN: 只有 Audio 域改变缓冲生命周期，单生产者单消费者写入不获取循环锁。 */
        if (lost_.load())
            return {0, audio::WriteStatus::DeviceUnavailable};
        if (auto status{state_.validate_write(pcm)}; status != audio::WriteStatus::Ok)
            return {0, status};
        return buffer_->write(pcm);
    }

    domain::Result<audio::OutputTiming> query_timing() const override
    {
        if (!state_.is_open())
            return OutputState::invalid_state();
        if (lost_.load())
            return unavailable();
        return buffer_ ? buffer_->timing() : audio::OutputTiming{};
    }

    audio::Status pause() override
    {
        if (!state_.is_running())
            return OutputState::invalid_state();
        LoopGuard guard{loop_.get()};
        if (lost_.load() || pw_stream_set_active(stream_.get(), false) < 0)
            return unavailable();
        return state_.pause();
    }

    audio::Status stop() override
    {
        if (!state_.is_open())
            return OutputState::invalid_state();
        LoopGuard  guard{loop_.get()};
        const auto inactive{pw_stream_set_active(stream_.get(), false)};
        const auto flushed{pw_stream_flush(stream_.get(), false)};
        buffer_.reset();
        auto result{state_.stop()};
        if (inactive < 0 || flushed < 0 || lost_.load())
            return unavailable();
        return result;
    }

    void close() noexcept override
    {
        /* en: Join outside the loop lock before releasing callback data.
           zh_CN: 在循环锁外等待线程退出，再释放回调所需数据。 */
        if (started_)
            pw_thread_loop_stop(loop_.get());
        started_ = false;
        stream_.reset();
        loop_.reset();
        buffer_.reset();
        state_.close();
        streaming_ = false;
        lost_.store(false);
    }

    audio::Status set_volume(float gain) override
    {
        if (auto result{OutputState::validate_volume(gain)}; !result)
            return result;
        gain_.store(gain);
        return {};
    }

private:
    bool connect_stream(audio::PcmFormat format)
    {
        LoopGuard guard{loop_.get()};
        auto* props{pw_properties_new(PW_KEY_MEDIA_TYPE, "Audio", PW_KEY_MEDIA_CATEGORY, "Playback", PW_KEY_MEDIA_ROLE,
                                      "Music", nullptr)};
        if (!props)
            return false;
        stream_.reset(pw_stream_new_simple(pw_thread_loop_get_loop(loop_.get()), "ToneFerry", props, &events_, this));
        if (!stream_)
            return false;
        spa_audio_info_raw info{};
        info.rate     = format.sampleRate_;
        info.format   = format.sampleType_ == audio::SampleType::Float32 ? SPA_AUDIO_FORMAT_F32 : SPA_AUDIO_FORMAT_S16;
        info.channels = format.layout_ == audio::ChannelLayout::Mono ? 1 : 2;
        info.position[0] = info.channels == 1 ? SPA_AUDIO_CHANNEL_MONO : SPA_AUDIO_CHANNEL_FL;
        if (info.channels == 2)
            info.position[1] = SPA_AUDIO_CHANNEL_FR;
        std::array<std::uint8_t, 1024> storage{};
        spa_pod_builder                builder{};
        spa_pod_builder_init(&builder, storage.data(), storage.size());
        const auto* pod{spa_format_audio_raw_build(&builder, SPA_PARAM_EnumFormat, &info)};
        /* en: No RT_PROCESS. Callbacks share the loop lock with controls. An unlinked node can
           reach PAUSED, so require STREAMING before accepting a default route.
           zh_CN: 不启用 RT_PROCESS，回调与控制共用循环锁。未连接的节点也能进入 PAUSED，
           因此确认进入 STREAMING 后才接受默认路由。 */
        constexpr auto flags{static_cast<pw_stream_flags>(PW_STREAM_FLAG_AUTOCONNECT | PW_STREAM_FLAG_MAP_BUFFERS)};
        timespec       deadline{};
        if (!pod || pw_thread_loop_get_time(loop_.get(), &deadline, 2'000'000'000) < 0 ||
            pw_stream_connect(stream_.get(), PW_DIRECTION_OUTPUT, PW_ID_ANY, flags, &pod, 1) < 0)
            return false;
        while (!streaming_ && !lost_.load())
        {
            if (pw_thread_loop_timed_wait_full(loop_.get(), &deadline) < 0)
                return false;
        }
        return !lost_.load() && pw_stream_set_active(stream_.get(), false) >= 0;
    }

    void process() noexcept
    {
        auto* buffer{pw_stream_dequeue_buffer(stream_.get())};
        if (!buffer)
            return;
        auto*      plane{buffer->buffer && buffer->buffer->n_datas ? buffer->buffer->datas : nullptr};
        const auto stride{state_.format().bytes_per_frame()};
        if (!plane || !plane->data || !plane->chunk || plane->maxsize < stride)
        {
            pw_stream_return_buffer(stream_.get(), buffer);
            lost_.store(true);
            return;
        }
        const auto frames{
            std::min<std::uint64_t>(plane->maxsize / stride, buffer->requested ? buffer->requested : 256)};
        std::span bytes{static_cast<std::byte*>(plane->data), static_cast<std::size_t>(frames * stride)};
        if (state_.is_running() && buffer_ && !lost_.load())
        {
            buffer_->fill(bytes);
            const auto gain{gain_.load()};
            if (gain != 1.0F)
            {
                if (state_.format().sampleType_ == audio::SampleType::Float32)
                    scale<float>(bytes, gain);
                else
                    scale<std::int16_t>(bytes, gain);
            }
        }
        else
            std::ranges::fill(bytes, std::byte{});
        plane->chunk->offset = 0;
        plane->chunk->stride = static_cast<std::int32_t>(stride);
        plane->chunk->size   = static_cast<std::uint32_t>(bytes.size());
        buffer->size         = frames;
        if (pw_stream_queue_buffer(stream_.get(), buffer) < 0)
            lost_.store(true);
    }

    OutputState                                                        state_;
    pw_stream_events                                                   events_{};
    std::unique_ptr<pw_thread_loop, decltype(&pw_thread_loop_destroy)> loop_{nullptr, pw_thread_loop_destroy};
    std::unique_ptr<pw_stream, decltype(&pw_stream_destroy)>           stream_{nullptr, pw_stream_destroy};
    std::optional<detail::QtOutputBuffer>                              buffer_;
    std::atomic<float>                                                 gain_{1.0F};
    std::atomic_bool                                                   lost_{};
    bool                                                               streaming_{};
    bool                                                               started_{};
};
} /* namespace */

std::unique_ptr<core::audio::IAudioOutput> make_pipewire_audio_output()
{
    return std::make_unique<PipeWireOutput>();
}

} /* namespace tone_ferry::platform::arch */
