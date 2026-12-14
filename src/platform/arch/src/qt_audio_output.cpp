module;

#include <QAudioSink>
#include <QMediaDevices>
#include <QThread>

#if defined(Q_OS_LINUX) && !defined(Q_OS_ANDROID)
#include <QSocketNotifier>
#include <QtMultimedia/private/qplatformmediaintegration_p.h>
#include <cerrno>
#include <pipewire/pipewire.h>
#endif

module ToneFerry.Platform.Arch.QtAudioOutput;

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

std::unexpected<domain::ServiceError> unavailable()
{
    return audio::detail::error(domain::ErrorCode::AudioDeviceUnavailable, "audio.device_unavailable");
}

audio::OutputDeviceView describe(const QAudioDevice& device)
{
    return {device.id().toHex().toStdString(), device.description().toStdString(), device.isDefault()};
}

QAudioFormat qt_format(audio::PcmFormat pcm)
{
    QAudioFormat format;
    format.setSampleRate(static_cast<int>(pcm.sampleRate_));
    format.setChannelConfig(pcm.layout_ == audio::ChannelLayout::Mono ? QAudioFormat::ChannelConfigMono
                                                                      : QAudioFormat::ChannelConfigStereo);
    format.setSampleFormat(pcm.sampleType_ == audio::SampleType::Float32 ? QAudioFormat::Float : QAudioFormat::Int16);
    return format;
}

std::optional<audio::PcmFormat> negotiate(const QAudioDevice& device, audio::PcmFormat requested)
{
    if (device.isFormatSupported(qt_format(requested)))
    {
        return requested;
    }
    const auto preferred{device.preferredFormat()};
    if (!preferred.isValid())
    {
        return std::nullopt;
    }
    using enum audio::ChannelLayout;
    using enum audio::SampleType;
    const auto mono{preferred.channelCount() == 1};
    const auto s16{preferred.sampleFormat() == QAudioFormat::Int16};
    for (const auto layout : {mono ? Mono : Stereo, mono ? Stereo : Mono})
    {
        for (const auto type : {s16 ? Signed16 : Float32, s16 ? Float32 : Signed16})
        {
            const audio::PcmFormat pcm{static_cast<std::uint32_t>(preferred.sampleRate()), layout, type};
            if (device.isFormatSupported(qt_format(pcm)))
            {
                return pcm;
            }
        }
    }
    return std::nullopt;
}

template <typename Sample> auto device_callback(std::shared_ptr<detail::QtOutputBuffer> buffer)
{
    return [buffer = std::move(buffer)](QSpan<Sample> samples) noexcept {
        buffer->fill(std::as_writable_bytes(std::span{samples.data(), static_cast<std::size_t>(samples.size())}));
    };
}

#if defined(Q_OS_LINUX) && !defined(Q_OS_ANDROID)
/* en: Qt's sink does not always report daemon loss. Listen to the same default PipeWire remote on the Qt device thread.
 * zh_CN: Qt 输出不一定报告服务断线；在 Qt 设备线程上监听同一默认 PipeWire 服务。
 */
class PipeWireConnectionWatch
{
public:
    explicit PipeWireConnectionWatch(std::atomic_bool& lost) : lost_{lost}
    {
    }

    [[nodiscard]] bool start()
    {
        if (!loop_ || !context_ || !core_ || pw_core_add_listener(core_.get(), &listener_, &kEvents, &lost_) < 0)
        {
            return false;
        }
        const auto fd{pw_loop_get_fd(loop_.get())};
        if (fd < 0)
        {
            return false;
        }
        notifier_.emplace(fd, QSocketNotifier::Read);
        QObject::connect(&*notifier_, &QSocketNotifier::activated, &*notifier_, [this] {
            pw_loop_enter(loop_.get());
            const auto result{pw_loop_iterate(loop_.get(), 0)};
            pw_loop_leave(loop_.get());
            if (result < 0 && result != -EINTR)
            {
                lost_.store(true);
            }
            if (lost_.load())
            {
                notifier_->setEnabled(false);
            }
        });
        return true;
    }

private:
    struct Library
    {
        Library()
        {
            pw_init(nullptr, nullptr);
        }

        ~Library()
        {
            pw_deinit();
        }
    } library_;

    static constexpr auto kEvents{[] {
        pw_core_events events{};
        events.version = PW_VERSION_CORE_EVENTS;
        events.error   = [](void* data, std::uint32_t id, int, int, const char*) noexcept {
            if (id == PW_ID_CORE)
            {
                static_cast<std::atomic_bool*>(data)->store(true);
            }
        };
        return events;
    }()};

    std::atomic_bool&                                          lost_;
    std::unique_ptr<pw_loop, decltype(&pw_loop_destroy)>       loop_{pw_loop_new(nullptr), &pw_loop_destroy};
    std::unique_ptr<pw_context, decltype(&pw_context_destroy)> context_{
        loop_ ? pw_context_new(loop_.get(), nullptr, 0) : nullptr, &pw_context_destroy};
    /* en: The listener stays alive until the core is destroyed; the notifier is removed before either.
     * zh_CN: 监听对象存活到 core 销毁；通知器先于两者移除。
     */
    spa_hook                                                listener_{};
    std::unique_ptr<pw_core, decltype(&pw_core_disconnect)> core_{
        context_ ? pw_context_connect(context_.get(), nullptr, 0) : nullptr, &pw_core_disconnect};
    std::optional<QSocketNotifier> notifier_;
};
#endif

class QtAudioOutput final : public audio::IAudioOutput
{
public:
    QtAudioOutput()
    {
        auto context{std::make_unique<QObject>()};
        thread_.start();
        if (!thread_.isRunning())
        {
            return;
        }
        context->moveToThread(&thread_);
        QObject::connect(&thread_, &QThread::finished, context.get(), &QObject::deleteLater);
        context_ = context.release();
    }

    ~QtAudioOutput() override
    {
        close();
        thread_.quit();
        thread_.wait();
    }

    [[nodiscard]] audio::DeviceList enumerate_devices() const override
    {
        if (!context_)
        {
            return {};
        }
        return on_device([] {
            audio::DeviceList result;
            for (const auto& device : QMediaDevices::audioOutputs())
            {
                result.push_back(describe(device));
            }
            return result;
        });
    }

    [[nodiscard]] audio::OptionalDevice default_device() const override
    {
        if (!context_)
        {
            return std::nullopt;
        }
        return on_device([] {
            const auto device{QMediaDevices::defaultAudioOutput()};
            return device.isNull() ? std::nullopt : audio::OptionalDevice{describe(device)};
        });
    }

    [[nodiscard]] std::string opened_device_name() const override
    {
        return format_ && !lost_.load() ? openedDeviceName_ : std::string{};
    }

    [[nodiscard]] domain::Result<audio::PcmFormat> open(audio::DeviceSelection selection,
                                                        audio::PcmFormat       requested) override
    {
        if (format_)
        {
            return OutputState::invalid_state();
        }
        if (selection.mode_ == audio::DeviceRouteMode::Fixed)
        {
            /* A fixed route must not silently migrate to speakers when a headset disappears. */
            return audio::detail::error(domain::ErrorCode::Unsupported, "audio.fixed_route_unsupported");
        }
        if (selection.mode_ != audio::DeviceRouteMode::FollowSystemDefault)
        {
            return audio::detail::error(domain::ErrorCode::InvalidArgument, "audio.invalid_route_mode");
        }
        if (!requested.sampleRate_ || !std::in_range<int>(requested.sampleRate_) || !requested.bytes_per_frame())
        {
            return audio::detail::error(domain::ErrorCode::InvalidArgument, "audio.invalid_pcm_format");
        }
        if (!context_)
        {
            return audio::detail::error(domain::ErrorCode::AudioDeviceUnavailable, "audio.device_thread_start_failed");
        }
        auto opened{on_device([this, requested]() -> domain::Result<audio::PcmFormat> {
            const auto device{QMediaDevices::defaultAudioOutput()};
            if (device.isNull())
            {
                return unavailable();
            }
#if defined(Q_OS_LINUX) && !defined(Q_OS_ANDROID)
            /* shortcut: reject PulseAudio until Qt safely handles stream restart after a server disconnect. */
            const auto backend{QPlatformMediaIntegration::audioBackendName()};
            if (backend == QLatin1StringView{"PulseAudio"})
            {
                return audio::detail::error(domain::ErrorCode::Unsupported, "audio.pulseaudio_output_unsupported");
            }
#endif
            const auto pcm{negotiate(device, requested)};
            if (!pcm)
            {
                return audio::detail::error(domain::ErrorCode::Unsupported, "audio.output_format_unsupported");
            }
            auto sink{std::make_unique<QAudioSink>(device, qt_format(*pcm))};
            if (sink->isNull())
            {
                return unavailable();
            }
#if defined(Q_OS_LINUX) && !defined(Q_OS_ANDROID)
            std::unique_ptr<PipeWireConnectionWatch> watch;
            if (backend == QLatin1StringView{"PipeWire"})
            {
                watch = std::make_unique<PipeWireConnectionWatch>(lost_);
                if (!watch->start())
                {
                    return unavailable();
                }
            }
#endif
            auto* devices{new QMediaDevices(sink.get())};
            QObject::connect(devices, &QMediaDevices::audioOutputsChanged, sink.get(),
                             [this, id = device.id(), stream = sink.get()] {
                                 /* The audio server may already have moved the stream by the time Qt notifies us. */
                                 if (QMediaDevices::defaultAudioOutput().id() != id && !lost_.exchange(true))
                                 {
                                     stream->reset();
                                 }
                             });
            QObject::connect(sink.get(), &QAudioSink::stateChanged, sink.get(),
                             [this](QtAudio::State state) { state_.store(state); });
            openedDeviceName_ = device.description().toUtf8().toStdString();
            sink->setVolume(gain_);
            sink_ = std::move(sink);
#if defined(Q_OS_LINUX) && !defined(Q_OS_ANDROID)
            connectionWatch_ = std::move(watch);
#endif
            return *pcm;
        })};
        if (opened)
        {
            format_ = *opened;
        }
        return opened;
    }

    [[nodiscard]] audio::Status start() override
    {
        if (!format_)
        {
            return OutputState::invalid_state();
        }
        if (lost_.load())
        {
            return unavailable();
        }
        if (buffer_ && state_.load() != QtAudio::SuspendedState)
        {
            return failed() ? audio::Status{unavailable()} : OutputState::invalid_state();
        }
        const bool resume{buffer_ != nullptr};
        if (!resume)
        {
            constexpr std::size_t kBufferFrames{8192};
            /* A retained Qt callback must never read the next start's queue. */
            buffer_ = std::make_shared<detail::QtOutputBuffer>(*format_, kBufferFrames);
        }
        if (!on_device([&] {
                if (lost_.load())
                {
                    return false;
                }
                if (resume)
                {
                    sink_->resume();
                }
                else if (format_->sampleType_ == audio::SampleType::Float32)
                {
                    sink_->start(device_callback<float>(buffer_));
                }
                else
                {
                    sink_->start(device_callback<std::int16_t>(buffer_));
                }
                state_.store(sink_->state());
                return sink_->error() == QtAudio::NoError && sink_->state() == QtAudio::ActiveState;
            }))
        {
            static_cast<void>(stop());
            return unavailable();
        }
        return {};
    }

    [[nodiscard]] audio::WriteResult submit_pcm(audio::PcmView pcm) noexcept override
    {
        if (failed())
        {
            return {0, audio::WriteStatus::DeviceUnavailable};
        }
        if (!buffer_ || state_.load() == QtAudio::SuspendedState)
        {
            return {0, audio::WriteStatus::InvalidState};
        }
        return buffer_->write(pcm);
    }

    [[nodiscard]] domain::Result<audio::OutputTiming> query_timing() const override
    {
        if (!format_)
        {
            return OutputState::invalid_state();
        }
        if (failed())
        {
            return unavailable();
        }
        return buffer_ ? buffer_->timing() : audio::OutputTiming{};
    }

    [[nodiscard]] audio::Status pause() override
    {
        if (failed())
        {
            return unavailable();
        }
        if (!buffer_ || state_.load() == QtAudio::SuspendedState)
        {
            return OutputState::invalid_state();
        }
        if (!on_device([this] {
                sink_->suspend();
                return !lost_.load() && sink_->state() == QtAudio::SuspendedState;
            }))
        {
            return unavailable();
        }
        return {};
    }

    [[nodiscard]] audio::Status stop() override
    {
        if (!format_)
        {
            return OutputState::invalid_state();
        }
        on_device([this] { sink_->reset(); });
        buffer_.reset();
        return {};
    }

    void close() noexcept override
    {
        if (format_)
        {
            on_device([this] {
                sink_->reset();
                sink_.reset();
#if defined(Q_OS_LINUX) && !defined(Q_OS_ANDROID)
                connectionWatch_.reset();
#endif
            });
            buffer_.reset();
            format_.reset();
            openedDeviceName_.clear();
            lost_.store(false);
        }
    }

    [[nodiscard]] audio::Status set_volume(float gain) override
    {
        if (auto valid{OutputState::validate_volume(gain)}; !valid)
        {
            return valid;
        }
        gain_ = gain;
        if (format_)
        {
            on_device([this, gain] { sink_->setVolume(gain); });
        }
        return {};
    }

private:
    /* The Core Audio lane has no Qt event loop. Only control calls cross this boundary. */
    template <typename Work> auto on_device(Work work) const -> std::invoke_result_t<Work>
    {
        std::packaged_task<std::invoke_result_t<Work>()> task{std::move(work)};
        auto                                             result{task.get_future()};
        QMetaObject::invokeMethod(context_, [&task] { task(); }, Qt::BlockingQueuedConnection);
        return result.get();
    }

    bool failed() const noexcept
    {
        return lost_.load() || (buffer_ && state_.load() == QtAudio::StoppedState);
    }

    QThread                     thread_;
    QObject*                    context_{};
    std::unique_ptr<QAudioSink> sink_;
    std::atomic<QtAudio::State> state_{QtAudio::StoppedState};
    std::atomic_bool            lost_{};
#if defined(Q_OS_LINUX) && !defined(Q_OS_ANDROID)
    std::unique_ptr<PipeWireConnectionWatch> connectionWatch_;
#endif
    std::shared_ptr<detail::QtOutputBuffer> buffer_;
    std::optional<audio::PcmFormat>         format_;
    std::string                             openedDeviceName_;
    float                                   gain_{1.0F};
};

} /* namespace */

std::unique_ptr<core::audio::IAudioOutput> make_qt_audio_output()
{
    return std::make_unique<QtAudioOutput>();
}

} /* namespace tone_ferry::platform::arch */
