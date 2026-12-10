module ToneFerry.Tools.SmokeSession;

import ToneFerry.Core.Domain;
import ToneFerry.Test.MockByteStream;

namespace tone_ferry::tools
{

namespace
{

namespace app    = tone_ferry::core::application;
namespace audio  = tone_ferry::core::audio;
namespace domain = tone_ferry::core::domain;
using domain::SteadyTimePoint;

app::Status prepare_selection(audio::IAudioOutput& output, audio::PcmFormat format, domain::LocalAssetId,
                              const domain::OperationContext&, std::stop_token)
{
    std::array<std::byte, kProbeFormat.bytes_per_frame()> frame{};
    audio::test::MockByteStream                           stream{std::vector<std::byte>(frame.size())};
    auto                                                  read{stream.read(frame)};
    if (!read)
    {
        return std::unexpected(std::move(read.error()));
    }
    if (read->bytes_ != frame.size() || format != kProbeFormat)
    {
        return std::unexpected(domain::ServiceError{
            .code_ = domain::ErrorCode::InvalidState, .messageKey_ = "host.invalid_probe_frame", .safeDetails_ = {}});
    }
    if (auto started{output.start()}; !started)
    {
        return started;
    }
    const auto written{output.submit_pcm({frame, 1})};
    auto       timing{output.query_timing()};
    auto       stopped{output.stop()};
    if (!timing)
    {
        return std::unexpected(std::move(timing.error()));
    }
    if (written.status_ != audio::WriteStatus::Ok || written.acceptedFrames_ != 1 || timing->renderedFrames_ != 1)
    {
        return std::unexpected(domain::ServiceError{.code_        = domain::ErrorCode::InvalidState,
                                                    .messageKey_  = "host.probe_frame_not_rendered",
                                                    .safeDetails_ = {}});
    }
    return stopped;
}

class MemorySource final : public app::ILocalTrackSource
{
public:
    const domain::LocalAssetId asset_{domain::Uuid::random_v4()};
    const domain::TrackId      track_{domain::Uuid::random_v4()};

    [[nodiscard]] domain::Result<domain::TrackId> find_track(domain::LocalAssetId requested,
                                                             const domain::OperationContext&) override
    {
        if (requested == asset_)
        {
            return track_;
        }
        return std::unexpected(domain::ServiceError{
            .code_ = domain::ErrorCode::NotFound, .messageKey_ = "host.asset_not_found", .safeDetails_ = {}});
    }
};

class MemoryCheckpointStore final : public app::IPlaybackCheckpointStore
{
public:
    std::optional<app::PlaybackCheckpoint> saved_;

    [[nodiscard]] app::Status save(app::PlaybackCheckpoint checkpoint, SteadyTimePoint) override
    {
        saved_ = std::move(checkpoint);
        return {};
    }
};

class SmokeServices final : public app::ICompositionServices
{
public:
    SmokeServices(const app::PlayerService& player, app::IPlaybackCheckpointStore& storage)
        : player_{player}, storage_{storage}
    {
    }

    [[nodiscard]] app::Status open_storage() override
    {
        return {};
    }

    [[nodiscard]] app::Status start_plugin_worker() override
    {
        return {};
    }

    void notify_closing() noexcept override
    {
    }

    [[nodiscard]] app::Status quiesce_work(SteadyTimePoint) noexcept override
    {
        return {};
    }

    [[nodiscard]] domain::Result<app::PlaybackCheckpoint>
    capture_playback_state(const domain::Result<audio::OutputTiming>&, SteadyTimePoint) override
    {
        return app::PlaybackCheckpoint::capture(player_);
    }

    [[nodiscard]] app::Status save_playback_state(app::PlaybackCheckpoint checkpoint, SteadyTimePoint deadline) override
    {
        return storage_.save(std::move(checkpoint), deadline);
    }

    [[nodiscard]] app::Status checkpoint_storage(SteadyTimePoint) override
    {
        return {};
    }

    void close_storage() noexcept override
    {
    }

    void release_platform() noexcept override
    {
    }

private:
    const app::PlayerService&      player_;
    app::IPlaybackCheckpointStore& storage_;
};

} /* namespace */

struct SmokeSession::State
{
    MemorySource          source_;
    MemoryCheckpointStore storage_;
    app::PlayerService    player_;
    app::CompositionRoot  root_{std::make_unique<SmokeServices>(player_, storage_), audio::make_null_audio_output()};
    app::PlaybackCommands commands_{root_, player_, source_, prepare_selection};
    app::SelectLocalItem  selection_{source_.asset_, domain::QueueItemId{domain::Uuid::random_v4()}};
};

SmokeSession::SmokeSession() : state_{std::make_unique<State>()}
{
}

SmokeSession::~SmokeSession() = default;

app::CompositionRoot& SmokeSession::root() noexcept
{
    return state_->root_;
}

app::PlaybackCommands& SmokeSession::commands() noexcept
{
    return state_->commands_;
}

app::SelectLocalItem SmokeSession::selection() const noexcept
{
    return state_->selection_;
}

bool SmokeSession::has_saved_selection() const noexcept
{
    const auto& saved{state_->storage_.saved_};
    return saved && saved->item_ == state_->selection_.item_ && saved->track_ == state_->source_.track_;
}

} /* namespace tone_ferry::tools */
