module ToneFerry.Platform.Arch.LocalPlaybackSession;

import ToneFerry.Platform.Arch.LocalFileHost;
import ToneFerry.Platform.FFmpeg.LocalFlacDecoder;
import ToneFerry.Platform.QuickJS;

namespace tone_ferry::platform::arch
{
namespace
{
namespace app     = core::application;
namespace audio   = core::audio;
namespace domain  = core::domain;
namespace plugin  = core::plugin;
namespace quickjs = platform::quickjs;
using namespace std::chrono_literals;

app::Status failure(domain::ErrorCode code, std::string_view key, std::optional<domain::OperationId> operation = {})
{
    return std::unexpected(domain::ServiceError{
        .code_ = code, .messageKey_ = std::string{key}, .operation_ = operation, .safeDetails_ = {}});
}

domain::OperationContext operation(domain::SteadyTimePoint deadline, domain::CancellationToken cancellation = {})
{
    return {.operationId_  = domain::OperationId{domain::Uuid::random_v4()},
            .deadline_     = deadline,
            .cancellation_ = std::move(cancellation),
            .retryBudget_  = {}};
}

class LocalServices final : public app::ICompositionServices
{
public:
    LocalServices(std::filesystem::path worker, std::vector<std::byte> archive,
                  std::optional<plugin::Ed25519PublicKey> key)
        : worker_{std::move(worker)}, archive_{std::move(archive)}, key_{key}
    {
    }

    app::Status start_plugin_worker() override
    {
        return ensure_provider(operation(domain::SteadyTimePoint::clock::now() + 5s));
    }
    app::Status ensure_provider(const domain::OperationContext& context)
    {
        if (provider_)
        {
            return {};
        }
        if (!key_ || archive_.empty())
        {
            return failure(domain::ErrorCode::Forbidden, "local_playback.local_provider_unconfigured");
        }
        auto session{quickjs::LocalProviderSession::start(worker_, archive_, key_, context)};
        if (!session)
        {
            return std::unexpected(std::move(session.error()));
        }
        provider_ = std::move(*session);
        return {};
    }
    app::Status stop_plugin_worker(domain::SteadyTimePoint deadline) override
    {
        const auto provider{std::move(provider_)};
        return provider ? provider->shutdown(operation(deadline)) : app::Status{};
    }
    app::Status open_storage() override
    {
        return {};
    }
    void notify_closing() noexcept override
    {
    }
    app::Status quiesce_work(domain::SteadyTimePoint) noexcept override
    {
        return {};
    }
    domain::Result<app::PlaybackCheckpoint> capture_playback_state(const domain::Result<audio::OutputTiming>&,
                                                                   domain::SteadyTimePoint) override
    {
        return app::PlaybackCheckpoint{};
    }
    app::Status save_playback_state(app::PlaybackCheckpoint, domain::SteadyTimePoint) override
    {
        return {};
    }
    app::Status checkpoint_storage(domain::SteadyTimePoint) override
    {
        return {};
    }
    void close_storage() noexcept override
    {
    }
    void release_platform() noexcept override
    {
    }

    void discard_failed_provider(domain::ErrorCode error) noexcept
    {
        /* en: A cancelled or failed exchange can close the Worker channel; retry through normal verification.
 * zh_CN: 取消或通信失败可能关闭 Worker 通道；下次仍走正常验签流程。
 */
        if (error != domain::ErrorCode::Unsupported)
        {
            provider_.reset();
        }
    }

    quickjs::LocalProviderSession& provider() noexcept
    {
        return *provider_;
    }

private:
    std::filesystem::path                          worker_;
    std::vector<std::byte>                         archive_;
    std::optional<plugin::Ed25519PublicKey>        key_;
    std::unique_ptr<quickjs::LocalProviderSession> provider_;
};

enum class Control
{
    Running,
    PauseRequested,
    Paused,
    ResumeRequested,
    Resumed
};

struct Track
{
    app::PlaybackEventContext attempt_;
    /* en: Keep each grant only for its track so repeated opens do not accumulate authorization.
 * zh_CN: 授权仅随本次曲目存活；连续打开不会累积授权。
 */
    std::unique_ptr<plugin::LocalMediaHost> host_{platform::arch::make_local_file_host()};
    std::optional<plugin::PlaybackRef>      playback_{};
    std::optional<app::OutputCheckpoint>    checkpoint_{};
    std::optional<domain::ErrorCode>        stopError_{};
    std::atomic<bool>                       startReady_{};
    std::atomic<Control>                    control_{Control::Running};
};

app::Status service_control(Track& track, audio::IAudioOutput& output, const domain::OperationContext& current)
{
    if (track.control_.load() != Control::PauseRequested)
    {
        return {};
    }
    if (auto paused{output.pause()}; !paused)
    {
        return paused;
    }
    /* en: Keep the decoder and unwritten PCM on Audio while waiting for resume or cancellation.
 * zh_CN: 等待继续或取消时，解码器和未写入 PCM 均保留在 Audio 域。
 */
    track.control_.store(Control::Paused);
    while (track.control_.load() == Control::Paused)
    {
        if (auto active{current.check_active(domain::SteadyTimePoint::clock::now())}; !active)
        {
            return active;
        }
        if (const auto timing{output.query_timing()}; !timing)
        {
            return std::unexpected(timing.error());
        }
        std::this_thread::sleep_for(5ms);
    }
    if (auto active{current.check_active(domain::SteadyTimePoint::clock::now())}; !active)
    {
        return active;
    }
    if (auto resumed{output.start()}; !resumed)
    {
        return resumed;
    }
    track.control_.store(Control::Resumed);
    return {};
}

app::Status finish_tail(Track& track, audio::IAudioOutput& output, audio::PcmFormat format,
                        const domain::OperationContext& current)
{
    /* en: shortcut: append one second of silence until the backend can confirm hardware drain.
 * zh_CN: 追加一秒静音作为缓冲；回调消费不等于硬件排空，待后端提供真实排空后替换。
 */
    const std::array<std::byte, 8192> silence{};
    const auto                        stride{format.bytes_per_frame()};
    std::size_t                       remaining{format.sampleRate_};
    auto                              deadline{domain::SteadyTimePoint::clock::now() + 5s};
    while (auto active{current.check_active(domain::SteadyTimePoint::clock::now())})
    {
        const auto began{domain::SteadyTimePoint::clock::now()};
        if (auto ready{service_control(track, output, current)}; !ready)
        {
            return ready;
        }
        const auto now{domain::SteadyTimePoint::clock::now()};
        if (auto stillActive{current.check_active(now)}; !stillActive)
        {
            return stillActive;
        }
        deadline += now - began;
        if (now >= deadline)
        {
            return failure(domain::ErrorCode::DeadlineExceeded, "local_playback.audio_tail_timeout",
                           current.operationId_);
        }
        if (remaining != 0)
        {
            const auto count{std::min(remaining, silence.size() / stride)};
            const auto written{output.submit_pcm({std::span{silence}.first(count * stride), count})};
            if (written.status_ != audio::WriteStatus::Ok && written.status_ != audio::WriteStatus::WouldBlock)
            {
                return failure(domain::ErrorCode::AudioDeviceUnavailable, "local_playback.audio_tail_rejected",
                               current.operationId_);
            }
            remaining -= written.acceptedFrames_;
        }
        const auto timing{output.query_timing()};
        if (!timing)
        {
            return std::unexpected(timing.error());
        }
        if (remaining == 0 && timing->queuedFrames_ == 0)
        {
            return {};
        }
        std::this_thread::sleep_for(5ms);
    }
    return current.check_active(domain::SteadyTimePoint::clock::now());
}

app::Status play_track(Track& track, audio::IAudioOutput& output, audio::PcmFormat format,
                       const domain::OperationContext& current, std::stop_token stop)
{
    const std::stop_callback cancel{stop, [&current] { current.cancellation_.cancel(); }};
    auto                     stream{track.host_->open_stream(*track.playback_, current)};
    if (!stream)
    {
        return std::unexpected(std::move(stream.error()));
    }
    app::Status played;
    try
    {
        played = output.start();
        if (played)
        {
            std::optional<audio::AudioClock> clock;
            played = platform::ffmpeg::submit_local_flac(
                **stream, output, format, current,
                [&] {
                    const auto now{domain::SteadyTimePoint::clock::now()};
                    clock.emplace(track.attempt_.session_, track.attempt_.generation_, format.sampleRate_, 0, now);
                    static_cast<void>(clock->set_running(true, now));
                    track.checkpoint_.emplace(app::PlaybackStarted{track.attempt_, now, 0}, clock->snapshot());
                    track.startReady_.store(true, std::memory_order_release);
                },
                [&] { return service_control(track, output, current); });
            if (clock)
            {
                /* en: Sample before adding the silence tail; padding is not media position.
 * zh_CN: 在追加静音前采样；补帧不计入媒体位置。
 */
                if (const auto timing{output.query_timing()})
                {
                    static_cast<void>(clock->observe({track.attempt_.session_, track.attempt_.generation_,
                                                      timing->renderedFrames_ + timing->queuedFrames_, *timing,
                                                      domain::SteadyTimePoint::clock::now()}));
                    track.checkpoint_->finalClock_ = clock->snapshot();
                }
            }
        }
        if (played)
        {
            played = finish_tail(track, output, format, current);
        }
    }
    catch (...)
    {
        played = failure(domain::ErrorCode::Internal, "local_playback.audio_task_failed", current.operationId_);
    }
    /* en: Stop before returning completion. If stop fails, close rather than leaving PCM queued.
 * zh_CN: 交付完成回执前先停止；若停止失败，关闭设备以免队列仍有 PCM。
 */
    try
    {
        auto stopped{output.stop()};
        if (stopped)
        {
            return played;
        }
    }
    catch (...)
    {
        /* en: Closing is also required when the backend throws during stop.
 * zh_CN: 后端在停止时抛出异常也必须关闭设备。
 */
    }
    output.close();
    track.stopError_ = domain::ErrorCode::AudioDeviceUnavailable;
    return failure(*track.stopError_, "local_playback.audio_stop_failed", current.operationId_);
}

} /* namespace */

class LocalPlaybackSession::Impl
{
public:
    Impl(std::unique_ptr<LocalServices> services, std::unique_ptr<audio::IAudioOutput> output)
        : services_{*services}, root_{std::move(services), std::move(output)}
    {
    }
    app::Status start()
    {
        return root_.start({.sampleRate_ = 48000});
    }

    app::Status open_file(std::filesystem::path path, std::string displayName)
    {
        if (closing_ || !root_.accepts_commands())
        {
            return failure(domain::ErrorCode::InvalidState, "local_playback.closed");
        }
        if (track_)
        {
            return failure(domain::ErrorCode::Busy, "local_playback.busy");
        }
        if (stopError_)
        {
            return failure(*stopError_, "local_playback.audio_closed");
        }
        try
        {
            const auto loaded{
                player_.handle(app::LoadCommand{.item_ = {.queueItem_  = domain::QueueItemId{domain::Uuid::random_v4()},
                                                          .track_      = domain::TrackId{domain::Uuid::random_v4()},
                                                          .durationMs_ = std::nullopt},
                                                .playImmediately_ = true}
                )
            };
            if (!loaded)
            {
                return std::unexpected(loaded.error().error_);
            }
            auto attempt{player_.event_context()};
            /* en: shortcut: cap the track at one hour until reads and output have separate timeouts.
 * zh_CN: 整轨上限一小时；读取和输出具备独立超时后移除。
 */
            attempt.deadline_ = domain::SteadyTimePoint::clock::now() + 1h;
            const domain::OperationContext context{.operationId_        = *attempt.operation_,
                                                   .playbackSessionId_  = attempt.session_,
                                                   .playbackGeneration_ = attempt.generation_,
                                                   .deadline_           = attempt.deadline_,
                                                   .cancellation_       = attempt.cancellation_.child(),
                                                   .retryBudget_        = {},
                                                   .provider_ =
                                                       domain::ProviderId{std::string{plugin::kOfficialLocalPluginId}}};
            auto                           track{std::make_shared<Track>(attempt)};
            finished_ = false;
            /* en: Authorize and resolve on Plugin; the worker only receives scoped references.
 * zh_CN: 在 Plugin 域授权和解析；Worker 只接收作用域受限的引用。
 */
            auto admitted{root_.post(
                app::WorkerDomain::Plugin, context,
                [this, track,
                 selection = plugin::LocalFileSelection{.path_ = path, .displayName_ = std::move(displayName)}](
                    const domain::OperationContext& current, std::stop_token stop) -> app::Status {
                    const std::stop_callback cancel{stop, [&current] { current.cancellation_.cancel(); }};
                    const auto               grant{track->host_->authorize(selection, current)};
                    if (!grant)
                    {
                        return std::unexpected(grant.error());
                    }
                    if (auto ready{services_.ensure_provider(current)}; !ready)
                    {
                        return ready;
                    }
                    auto&      provider{services_.provider()};
                    const auto imported{provider.import_local(*track->host_, grant->assetRef_, current)};
                    if (!imported)
                    {
                        services_.discard_failed_provider(imported.error().code_);
                        return std::unexpected(imported.error());
                    }
                    auto resolved{provider.resolve_playback(*track->host_, grant->assetRef_, current)};
                    if (!resolved)
                    {
                        services_.discard_failed_provider(resolved.error().code_);
                        return std::unexpected(std::move(resolved.error()));
                    }
                    track->playback_.emplace(std::move(*resolved));
                    return {};
                },
                [this, track, context](domain::OperationId, app::Status status) noexcept {
                    if (!status || closing_ || track->attempt_.cancellation_.is_cancelled())
                    {
                        finish(*track, std::move(status));
                        return;
                    }
                    try
                    {
                        static_cast<void>(player_.handle(app::BufferingStarted{track->attempt_}));
                        /* en: Reuse the operation context so Audio can redeem the same scoped reference.
 * zh_CN: 沿用同一操作上下文，使 Audio 能凭同一作用域的引用开流。
 */
                        auto queued{root_.post_audio(
                            context,
                            [track](audio::IAudioOutput& output, audio::PcmFormat format,
                                    const domain::OperationContext& current,
                                    std::stop_token stop) { return play_track(*track, output, format, current, stop); },
                            [this, track](domain::OperationId, app::Status result) noexcept {
                                finish(*track, std::move(result));
                            })};
                        if (!queued)
                        {
                            finish(*track, std::move(queued));
                        }
                    }
                    catch (...)
                    {
                        finish(*track, failure(domain::ErrorCode::Internal, "local_playback.audio_dispatch_failed"));
                    }
                })};
            if (!admitted)
            {
                finish(*track, std::unexpected(admitted.error()));
                return admitted;
            }
            track_ = std::move(track);
            return {};
        }
        catch (...)
        {
            if (player_.snapshot().session_)
            {
                static_cast<void>(player_.handle(app::StopCommand{}));
            }
            return failure(domain::ErrorCode::Internal, "local_playback.selection_failed");
        }
    }
    app::Status pause()
    {
        if (closing_ || !track_ || player_.snapshot().state_ != app::PlaybackState::Playing ||
            track_->control_.load() != Control::Running)
        {
            return failure(domain::ErrorCode::InvalidState, "local_playback.pause_unavailable");
        }
        return root_.dispatch([this] -> app::Status {
            auto paused{player_.handle(app::PauseCommand{})};
            if (!paused)
            {
                return std::unexpected(std::move(paused.error().error_));
            }
            track_->control_.store(Control::PauseRequested);
            return {};
        });
    }
    app::Status resume()
    {
        if (closing_ || !track_ || player_.snapshot().state_ != app::PlaybackState::Paused ||
            player_.snapshot().pendingPauseRequest_ || track_->control_.load() != Control::Paused)
        {
            return failure(domain::ErrorCode::InvalidState, "local_playback.resume_unavailable");
        }
        track_->control_.store(Control::ResumeRequested);
        return {};
    }
    app::Status stop()
    {
        if (closing_ || !track_ || track_->attempt_.cancellation_.is_cancelled())
        {
            return failure(domain::ErrorCode::InvalidState, "local_playback.nothing_to_stop");
        }
        return root_.dispatch([this] -> app::Status {
            auto stopped{player_.handle(app::StopCommand{})};
            return stopped ? app::Status{} : std::unexpected(std::move(stopped.error().error_));
        });
    }
    LocalPlaybackSnapshot poll()
    {
        while (root_.deliver_one())
        {
        }
        /* en: The start record is immutable once published; only completion reads the final clock.
 * zh_CN: 起播记录发布后不再改写；最终时钟只在任务完成后读取。
 */
        if (track_ && track_->startReady_.exchange(false, std::memory_order_acquire))
        {
            static_cast<void>(player_.handle(track_->checkpoint_->start_));
        }
        if (stopError_)
        {
            return {.state_ = LocalPlaybackState::OutputClosed, .error_ = stopError_};
        }
        if (track_ && player_.snapshot().state_ == app::PlaybackState::Paused)
        {
            const auto control{track_->control_.load()};
            if (control == Control::Paused)
            {
                if (const auto request{player_.snapshot().pendingPauseRequest_})
                {
                    static_cast<void>(
                        player_.handle(app::PlaybackPaused{track_->attempt_, request, {app::RetainedOutput{}}}));
                }
                return {.state_ = LocalPlaybackState::Paused};
            }
            if (control == Control::Resumed)
            {
                static_cast<void>(player_.handle(app::ResumeCommand{}));
                track_->control_.store(Control::Running);
            }
            else
            {
                return {.state_ = control == Control::PauseRequested ? LocalPlaybackState::Pausing
                                                                     : LocalPlaybackState::Resuming};
            }
        }
        const auto snapshot{player_.snapshot()};
        switch (snapshot.state_)
        {
        case app::PlaybackState::Idle:
            return {};
        case app::PlaybackState::Playing:
            return {.state_ = LocalPlaybackState::Playing};
        case app::PlaybackState::Stopped:
            return {.state_ = track_      ? LocalPlaybackState::Stopping
                              : finished_ ? LocalPlaybackState::Finished
                                          : LocalPlaybackState::Stopped};
        case app::PlaybackState::Failed:
            return {.state_ = LocalPlaybackState::Failed, .error_ = snapshot.error_->code_};
        default:
            return {.state_ = LocalPlaybackState::Opening};
        }
    }
    app::Status shutdown()
    {
        closing_ = true;
        return root_.shutdown();
    }

private:
    void finish(const Track& track, app::Status result) noexcept
    {
        track_.reset();
        if (closing_)
        {
            return;
        }
        stopError_ = track.stopError_;
        if (track.attempt_.cancellation_.is_cancelled())
        {
            /* en: Stop already invalidated this attempt; completion only settles the physical output.
 * zh_CN: 停止命令已使本代失效；完成回执只确认底层输出收尾。
 */
            return;
        }
        if (result)
        {
            /* en: The Alpha tail is not hardware-drain evidence. Report only the observed device stop.
 * zh_CN: Alpha 的静音尾部不证明硬件排空；仅报告已观察到的设备停止。
 */
            static_cast<void>(player_.handle(app::PlaybackStopped{track.attempt_}));
            finished_ = true;
        }
        else
        {
            static_cast<void>(player_.handle(app::PlaybackFailed{
                track.attempt_, {.error_ = std::move(result.error()), .checkpoint_ = track.checkpoint_}
            }));
        }
    }

    LocalServices&                   services_;
    app::CompositionRoot             root_;
    app::PlayerService               player_;
    std::shared_ptr<Track>           track_;
    std::optional<domain::ErrorCode> stopError_{};
    bool                             finished_{};
    bool                             closing_{};
};

LocalPlaybackSession::LocalPlaybackSession(std::filesystem::path worker, std::vector<std::byte> archive,
                                           std::optional<plugin::Ed25519PublicKey> key,
                                           std::unique_ptr<audio::IAudioOutput>    output)
    : impl_{std::make_unique<Impl>(std::make_unique<LocalServices>(std::move(worker), std::move(archive), key),
                                   std::move(output))}
{
}
LocalPlaybackSession::~LocalPlaybackSession()
{
    try
    {
        static_cast<void>(shutdown());
    }
    catch (...)
    {
        /* en: CompositionRoot has released resources; explicit shutdown reports the failure.
 * zh_CN: 组合根已回收资源；由显式关停报告错误。
 */
    }
}
app::Status LocalPlaybackSession::start()
{
    return impl_->start();
}
app::Status LocalPlaybackSession::open_file(std::filesystem::path path, std::string displayName)
{
    return impl_->open_file(std::move(path), std::move(displayName));
}
app::Status LocalPlaybackSession::pause()
{
    return impl_->pause();
}
app::Status LocalPlaybackSession::resume()
{
    return impl_->resume();
}
app::Status LocalPlaybackSession::stop()
{
    return impl_->stop();
}
LocalPlaybackSnapshot LocalPlaybackSession::poll()
{
    return impl_->poll();
}
app::Status LocalPlaybackSession::shutdown()
{
    return impl_->shutdown();
}

} /* namespace tone_ferry::platform::arch */
