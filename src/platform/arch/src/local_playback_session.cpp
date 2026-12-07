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
        if (!key_ || archive_.empty())
        {
            return failure(domain::ErrorCode::Forbidden, "local_playback.local_provider_unconfigured");
        }
        auto session{quickjs::LocalProviderSession::start(worker_, archive_, key_,
                                                          operation(domain::SteadyTimePoint::clock::now() + 5s))};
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

struct Track
{
    /* en: Keep each grant only for its track so repeated opens do not accumulate authorization.
 * zh_CN: 授权仅随本次曲目存活；连续打开不会累积授权。
 */
    std::unique_ptr<plugin::LocalMediaHost> host_{platform::arch::make_local_file_host()};
    std::optional<plugin::PlaybackRef>      playback_{};
    std::atomic<bool>                       started_{};
};

app::Status finish_tail(audio::IAudioOutput& output, audio::PcmFormat format, const domain::OperationContext& current)
{
    /* en: shortcut: append one second of silence until the backend can confirm hardware drain.
 * zh_CN: 追加一秒静音作为缓冲；回调消费不等于硬件排空，待后端提供真实排空后替换。
 */
    const std::array<std::byte, 8192> silence{};
    const auto                        stride{format.bytes_per_frame()};
    std::size_t                       remaining{format.sampleRate_};
    const auto                        deadline{std::min(current.deadline_, domain::SteadyTimePoint::clock::now() + 5s)};
    while (auto active{current.check_active(domain::SteadyTimePoint::clock::now())})
    {
        if (domain::SteadyTimePoint::clock::now() >= deadline)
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
            played = platform::ffmpeg::submit_local_flac(**stream, output, format, current,
                                                         [&track] { track.started_.store(true); });
        }
        if (played)
        {
            played = finish_tail(output, format, current);
        }
    }
    catch (...)
    {
        static_cast<void>(output.stop());
        throw;
    }
    /* en: Stop even on failure, but preserve the earlier playback error if stopping also fails.
 * zh_CN: 失败时也要停止设备；如果停止同样失败，优先报告原播放错误。
 */
    auto stopped{output.stop()};
    return played ? std::move(stopped) : std::move(played);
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
        try
        {
            auto track{std::make_shared<Track>()};
            /* en: shortcut: cap the track at one hour until reads and output have separate timeouts.
 * zh_CN: 整轨上限一小时；读取和输出具备独立超时后移除。
 */
            auto context{operation(domain::SteadyTimePoint::clock::now() + 1h, root_.work_cancellation().child())};
            context.provider_           = domain::ProviderId{std::string{plugin::kOfficialLocalPluginId}};
            context.playbackSessionId_  = domain::PlaybackSessionId{domain::Uuid::random_v4()};
            context.playbackGeneration_ = 1;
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
                    auto&      provider{services_.provider()};
                    const auto imported{provider.import_local(*track->host_, grant->assetRef_, current)};
                    if (!imported)
                    {
                        return std::unexpected(imported.error());
                    }
                    auto resolved{provider.resolve_playback(*track->host_, grant->assetRef_, current)};
                    if (!resolved)
                    {
                        return std::unexpected(std::move(resolved.error()));
                    }
                    track->playback_.emplace(std::move(*resolved));
                    return {};
                },
                [this, track, context](domain::OperationId, app::Status status) noexcept {
                    if (!status || closing_)
                    {
                        if (status)
                        {
                            snapshot_ = {.state_ = LocalPlaybackState::Failed, .error_ = domain::ErrorCode::Cancelled};
                            track_.reset();
                        }
                        else
                        {
                            finish(std::move(status));
                        }
                        return;
                    }
                    try
                    {
                        /* en: Reuse the operation context so Audio can redeem the same scoped reference.
 * zh_CN: 沿用同一操作上下文，使 Audio 能凭同一作用域的引用开流。
 */
                        auto queued{root_.post_audio(
                            context,
                            [track](audio::IAudioOutput& output, audio::PcmFormat format,
                                    const domain::OperationContext& current,
                                    std::stop_token stop) { return play_track(*track, output, format, current, stop); },
                            [this](domain::OperationId, app::Status result) noexcept { finish(std::move(result)); })};
                        if (!queued)
                        {
                            finish(std::move(queued));
                        }
                    }
                    catch (...)
                    {
                        finish(failure(domain::ErrorCode::Internal, "local_playback.audio_dispatch_failed"));
                    }
                })};
            if (!admitted)
            {
                return admitted;
            }
            track_    = std::move(track);
            snapshot_ = {.state_ = LocalPlaybackState::Opening};
            return {};
        }
        catch (...)
        {
            return failure(domain::ErrorCode::Internal, "local_playback.selection_failed");
        }
    }
    LocalPlaybackSnapshot poll()
    {
        while (root_.deliver_one())
        {
        }
        if (track_ && track_->started_.load())
        {
            snapshot_.state_ = LocalPlaybackState::Playing;
        }
        return snapshot_;
    }
    app::Status shutdown()
    {
        closing_ = true;
        return root_.shutdown();
    }

private:
    void finish(app::Status result) noexcept
    {
        track_.reset();
        snapshot_ = result
                        ? LocalPlaybackSnapshot{.state_ = LocalPlaybackState::Finished}
                        : LocalPlaybackSnapshot{.state_ = LocalPlaybackState::Failed, .error_ = result.error().code_};
    }

    LocalServices&         services_;
    app::CompositionRoot   root_;
    std::shared_ptr<Track> track_;
    LocalPlaybackSnapshot  snapshot_{};
    bool                   closing_{};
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
LocalPlaybackSnapshot LocalPlaybackSession::poll()
{
    return impl_->poll();
}
app::Status LocalPlaybackSession::shutdown()
{
    return impl_->shutdown();
}

} /* namespace tone_ferry::platform::arch */
