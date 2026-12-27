module;

#include <pulse/pulseaudio.h>

module ToneFerry.Platform.Arch.WslgAudioOutput;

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
using namespace std::chrono_literals;

auto unavailable()
{
    return audio::detail::error(domain::ErrorCode::AudioDeviceUnavailable, "audio.wslg_output_unavailable");
}

struct LoopLock
{
    pa_threaded_mainloop* loop_;

    void lock()
    {
        pa_threaded_mainloop_lock(loop_);
    }

    void unlock()
    {
        pa_threaded_mainloop_unlock(loop_);
    }
};

class WslgOutput final : public audio::IAudioOutput
{
public:
    ~WslgOutput() override
    {
        close();
    }

    audio::OptionalDevice default_device() const override
    {
        if (name_.empty() || lost_.load())
            return {};
        return audio::OutputDeviceView{name_, name_, true};
    }

    audio::DeviceList enumerate_devices() const override
    {
        if (auto device{default_device()})
            return {*device};
        return {};
    }

    std::string opened_device_name() const override
    {
        return name_;
    }

    domain::Result<audio::PcmFormat> open(audio::DeviceSelection selection, audio::PcmFormat requested) override
    {
        if (selection.mode_ != audio::DeviceRouteMode::FollowSystemDefault)
            return audio::detail::error(domain::ErrorCode::Unsupported, "audio.fixed_route_unsupported");
        if (!requested.bytes_per_frame() || !pa_sample_rate_valid(requested.sampleRate_))
            return audio::detail::error(domain::ErrorCode::InvalidArgument, "audio.invalid_pcm_format");
        requested.sampleType_ = audio::SampleType::Float32;
        auto result{state_.open(requested)};
        if (!result)
            return result;
        if (!connect(requested))
        {
            close();
            return unavailable();
        }
        return result;
    }

    audio::Status start() override
    {
        if (!state_.is_open() || state_.is_running())
            return OutputState::invalid_state();
        std::scoped_lock guard{lock_};
        if (lost_.load())
            return unavailable();
        if (!buffer_)
            buffer_.emplace(state_.format(), 8192);
        if (!request(pa_stream_cork(stream_.get(), 0, completed, this)))
            return unavailable();
        playing_ = true;
        /* en: A request made while corked need not be repeated on resume.
         * zh_CN: 暂停时已发出的写入请求在恢复后不一定重发，需主动补充可写空间。 */
        write_requested(pa_stream_writable_size(stream_.get()));
        if (lost_.load())
            return unavailable();
        return state_.start();
    }

    audio::WriteResult submit_pcm(audio::PcmView pcm) noexcept override
    {
        if (lost_.load())
            return {0, audio::WriteStatus::DeviceUnavailable};
        if (const auto status{state_.validate_write(pcm)}; status != audio::WriteStatus::Ok)
            return {0, status};
        return buffer_->write(pcm);
    }

    domain::Result<audio::OutputTiming> query_timing() const override
    {
        if (!state_.is_open())
            return OutputState::invalid_state();
        if (!buffer_)
            return audio::OutputTiming{};
        if (lost_.load())
            return unavailable();
        return buffer_->timing();
    }

    audio::Status pause() override
    {
        if (!state_.is_running())
            return OutputState::invalid_state();
        std::scoped_lock guard{lock_};
        playing_ = false;
        if (lost_.load() || !request(pa_stream_cork(stream_.get(), 1, completed, this)))
            return unavailable();
        return state_.pause();
    }

    audio::Status stop() override
    {
        if (!state_.is_open())
            return OutputState::invalid_state();
        std::scoped_lock guard{lock_};
        playing_ = false;
        buffer_.reset();
        auto result{state_.stop()};
        /* en: A disconnected stream has no server queue to flush. Keep the loss latched for
         * subsequent starts, but let shutdown observe the stopped, empty local queue.
         * zh_CN: 已断开的流没有可刷新的服务端队列。保留断连状态以拒绝后续启动，
         * 同时允许关停流程读取已停止且清空的本地队列。 */
        if (!PA_CONTEXT_IS_GOOD(pa_context_get_state(context_.get())) ||
            !PA_STREAM_IS_GOOD(pa_stream_get_state(stream_.get())))
            return result;
        if (lost_.load() || !request(pa_stream_cork(stream_.get(), 1, completed, this)) ||
            !request(pa_stream_flush(stream_.get(), completed, this)))
            return unavailable();
        return result;
    }

    void close() noexcept override
    {
        /* en: Stop callbacks without holding their lock before destroying the stream and its ring.
         * zh_CN: 不持有回调锁地停止事件循环，确保回调退出后再释放流和环形缓冲区。 */
        if (started_)
            pa_threaded_mainloop_stop(loop_.get());
        started_ = false;
        if (stream_)
            pa_stream_disconnect(stream_.get());
        stream_.reset();
        if (context_)
            pa_context_disconnect(context_.get());
        context_.reset();
        loop_.reset();
        buffer_.reset();
        name_.clear();
        state_.close();
        playing_ = false;
        lost_.store(false);
    }

    audio::Status set_volume(float gain) override
    {
        if (auto valid{OutputState::validate_volume(gain)}; !valid)
            return valid;
        gain_.store(gain);
        return {};
    }

private:
    static void completed(pa_stream*, int ok, void* data) noexcept
    {
        if (!ok)
            static_cast<WslgOutput*>(data)->lost_.store(true);
    }

    bool request(pa_operation* operation)
    {
        if (!operation)
        {
            lost_.store(true);
            return false;
        }
        pa_operation_unref(operation);
        return true;
    }

    bool connect(audio::PcmFormat format)
    {
        loop_.reset(pa_threaded_mainloop_new());
        if (!loop_)
            return false;
        lock_.loop_ = loop_.get();
        context_.reset(pa_context_new(pa_threaded_mainloop_get_api(loop_.get()), "ToneFerry"));
        if (!context_)
            return false;
        pa_context_set_state_callback(
            context_.get(),
            [](pa_context* context, void* data) noexcept {
                if (!PA_CONTEXT_IS_GOOD(pa_context_get_state(context)))
                    static_cast<WslgOutput*>(data)->lost_.store(true);
            },
            this);
        if (pa_context_connect(context_.get(), "unix:/mnt/wslg/PulseServer", PA_CONTEXT_NOAUTOSPAWN, nullptr) < 0 ||
            pa_threaded_mainloop_start(loop_.get()) < 0)
            return false;
        started_ = true;
        /* en: Bound both handshake phases on Audio. Release the loop lock between observations
         * so a stalled or disconnected server cannot keep startup waiting indefinitely.
         * zh_CN: 在 Audio 域为两阶段握手共用截止时间，检查间释放循环锁，避免服务端停滞或断连导致启动无限等待。 */
        const auto deadline{std::chrono::steady_clock::now() + 2s};
        while (!lost_.load() && std::chrono::steady_clock::now() < deadline)
        {
            {
                std::scoped_lock guard{lock_};
                if (!stream_ && pa_context_get_state(context_.get()) == PA_CONTEXT_READY && !create_stream(format))
                    return false;
                if (stream_ && pa_stream_get_state(stream_.get()) == PA_STREAM_READY)
                {
                    if (const auto* name{pa_stream_get_device_name(stream_.get())})
                        name_ = name;
                    return true;
                }
            }
            std::this_thread::sleep_for(5ms);
        }
        return false;
    }

    bool create_stream(audio::PcmFormat format)
    {
        const pa_sample_spec spec{PA_SAMPLE_FLOAT32NE, format.sampleRate_,
                                  static_cast<std::uint8_t>(format.layout_ == audio::ChannelLayout::Mono ? 1 : 2)};
        stream_.reset(pa_stream_new(context_.get(), "Local playback", &spec, nullptr));
        if (!stream_)
            return false;
        pa_stream_set_state_callback(
            stream_.get(),
            [](pa_stream* stream, void* data) noexcept {
                if (!PA_STREAM_IS_GOOD(pa_stream_get_state(stream)))
                    static_cast<WslgOutput*>(data)->lost_.store(true);
            },
            this);
        pa_stream_set_write_callback(
            stream_.get(),
            [](pa_stream*, std::size_t bytes, void* data) noexcept {
                static_cast<WslgOutput*>(data)->write_requested(bytes);
            },
            this);
        const auto           size{static_cast<std::uint32_t>(pa_usec_to_bytes(40000, &spec))};
        const pa_buffer_attr attr{UINT32_MAX, size, 0, UINT32_MAX, UINT32_MAX};
        return pa_stream_connect_playback(stream_.get(), nullptr, &attr, PA_STREAM_START_CORKED, nullptr, nullptr) >= 0;
    }

    void write_requested(std::size_t bytes) noexcept
    {
        if (!playing_ || !bytes || lost_.load())
            return;
        void* output{};
        if (bytes == std::numeric_limits<std::size_t>::max() ||
            pa_stream_begin_write(stream_.get(), &output, &bytes) < 0 || !output)
        {
            lost_.store(true);
            return;
        }
        /* en: Scale only our stream. Device-wide Pulse volume would change other WSLg clients.
         * zh_CN: 仅缩放本流的样本，避免改动 Pulse 设备音量而影响其他 WSLg 客户端。 */
        auto samples{
            std::span{static_cast<float*>(output), bytes / sizeof(float)}
        };
        buffer_->fill(std::as_writable_bytes(samples));
        const float gain{gain_.load()};
        for (auto& sample : samples)
            sample *= gain;
        if (pa_stream_write(stream_.get(), output, bytes, nullptr, 0, PA_SEEK_RELATIVE) < 0)
            lost_.store(true);
    }

    OutputState                                                                 state_;
    std::unique_ptr<pa_threaded_mainloop, decltype(&pa_threaded_mainloop_free)> loop_{nullptr,
                                                                                      pa_threaded_mainloop_free};
    std::unique_ptr<pa_context, decltype(&pa_context_unref)>                    context_{nullptr, pa_context_unref};
    std::unique_ptr<pa_stream, decltype(&pa_stream_unref)>                      stream_{nullptr, pa_stream_unref};
    LoopLock                                                                    lock_{};
    std::optional<detail::QtOutputBuffer>                                       buffer_;
    std::string                                                                 name_;
    std::atomic<float>                                                          gain_{1.0F};
    std::atomic_bool                                                            lost_{};
    bool                                                                        started_{};
    bool                                                                        playing_{};
};
} /* namespace */

std::unique_ptr<core::audio::IAudioOutput> make_wslg_audio_output()
{
    return std::make_unique<WslgOutput>();
}

} /* namespace tone_ferry::platform::arch */
