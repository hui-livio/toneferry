#include <cstdlib>

import std;
import ToneFerry.Core.Application;
import ToneFerry.Core.Audio;
import ToneFerry.Core.Domain;
import ToneFerry.Test.MockByteStream;

namespace {

namespace app    = tone_ferry::core::application;
namespace audio  = tone_ferry::core::audio;
namespace domain = tone_ferry::core::domain;
using domain::SteadyTimePoint;

constexpr audio::PcmFormat kProbeFormat{
    .sampleRate_ = 48000, .layout_ = audio::ChannelLayout::Mono, .sampleType_ = audio::SampleType::Signed16};

app::Status prepare_selection(audio::IAudioOutput& output, audio::PcmFormat format, domain::LocalAssetId,
                              const domain::OperationContext&, std::stop_token) {
    std::array<std::byte, kProbeFormat.bytes_per_frame()> frame{};
    audio::test::MockByteStream                           stream{std::vector<std::byte>(frame.size())};
    auto                                                  read{stream.read(frame)};
    if (!read) {
        return std::unexpected(std::move(read.error()));
    }
    if (read->bytes_ != frame.size() || format != kProbeFormat) {
        return std::unexpected(domain::ServiceError{
            .code_ = domain::ErrorCode::InvalidState, .messageKey_ = "host.invalid_probe_frame", .safeDetails_ = {}});
    }
    if (auto started{output.start()}; !started) {
        return started;
    }
    const auto written{output.submit_pcm({frame, 1})};
    auto       timing{output.query_timing()};
    auto       stopped{output.stop()};
    if (!timing) {
        return std::unexpected(std::move(timing.error()));
    }
    if (written.status_ != audio::WriteStatus::Ok || written.acceptedFrames_ != 1 || timing->renderedFrames_ != 1) {
        return std::unexpected(domain::ServiceError{.code_        = domain::ErrorCode::InvalidState,
                                                    .messageKey_  = "host.probe_frame_not_rendered",
                                                    .safeDetails_ = {}});
    }
    return stopped;
}

class MemorySource final : public app::ILocalTrackSource {
public:
    const domain::LocalAssetId asset_{domain::Uuid::random_v4()};
    const domain::TrackId      track_{domain::Uuid::random_v4()};

    [[nodiscard]] domain::Result<domain::TrackId> find_track(domain::LocalAssetId requested,
                                                             const domain::OperationContext&) override {
        if (requested == asset_) {
            return track_;
        }
        return std::unexpected(domain::ServiceError{
            .code_ = domain::ErrorCode::NotFound, .messageKey_ = "host.asset_not_found", .safeDetails_ = {}});
    }
};

class MemoryCheckpointStore final : public app::IPlaybackCheckpointStore {
public:
    std::optional<app::PlaybackCheckpoint> saved_;

    [[nodiscard]] app::Status save(app::PlaybackCheckpoint checkpoint, SteadyTimePoint) override {
        saved_ = std::move(checkpoint);
        return {};
    }
};

class HeadlessServices final : public app::ICompositionServices {
public:
    HeadlessServices(const app::PlayerService& player, app::IPlaybackCheckpointStore& storage)
        : player_(player), storage_(storage) {}
    [[nodiscard]] app::Status open_storage() override { return {}; }
    [[nodiscard]] app::Status start_plugin_worker() override { return {}; }
    void notify_closing() noexcept override {}
    [[nodiscard]] app::Status quiesce_work(SteadyTimePoint) noexcept override { return {}; }
    [[nodiscard]] domain::Result<app::PlaybackCheckpoint>
    capture_playback_state(const domain::Result<audio::OutputTiming>&, SteadyTimePoint) override {
        return app::PlaybackCheckpoint::capture(player_);
    }
    [[nodiscard]] app::Status save_playback_state(app::PlaybackCheckpoint checkpoint,
                                                  SteadyTimePoint         deadline) override {
        return storage_.save(std::move(checkpoint), deadline);
    }
    [[nodiscard]] app::Status checkpoint_storage(SteadyTimePoint) override { return {}; }
    void close_storage() noexcept override {}
    void release_platform() noexcept override {}

private:
    const app::PlayerService&      player_;
    app::IPlaybackCheckpointStore& storage_;
};

} /* namespace */

int main() {
    using domain::Uuid;
    const auto roundTrips = [](const Uuid& uuid) { return Uuid::parse(uuid.to_string()) == uuid; };
    if (!roundTrips(Uuid::random_v4()) || !roundTrips(Uuid::time_v7())) {
        std::cerr << "UUID backend failed round-trip validation\n";
        return EXIT_FAILURE;
    }

    MemorySource                           source;
    MemoryCheckpointStore                  storage;
    app::PlayerService                     player;
    std::optional<app::PlayerCommandReply> reply{};
    app::CompositionRoot  root{std::make_unique<HeadlessServices>(player, storage), audio::make_null_audio_output()};
    app::PlaybackCommands commands{root, player, source, prepare_selection};
    using enum app::HostOperation;
    if (!app::run_logged_host_operation(std::clog, Start, [&] { return root.start(kProbeFormat); })) {
        return EXIT_FAILURE;
    }
    const app::SelectLocalItem     selection{source.asset_, domain::QueueItemId{Uuid::random_v4()}};
    const domain::OperationContext context{.operationId_  = domain::OperationId{Uuid::random_v4()},
                                           .deadline_     = SteadyTimePoint::clock::now() + std::chrono::seconds{5},
                                           .cancellation_ = root.work_cancellation().child(),
                                           .retryBudget_  = {}};
    const bool selected{app::run_logged_host_operation(std::clog, Dispatch, context.operationId_, [&] -> app::Status {
        auto admitted{commands.submit(selection, context,
                                      [&](app::PlayerCommandReply result) noexcept { reply = std::move(result); })};
        if (!admitted) {
            return admitted;
        }
        while (!reply && root.deliver_one(true)) {
        }
        if (!reply || reply->operation_ != context.operationId_) {
            return std::unexpected(domain::ServiceError{.code_        = domain::ErrorCode::Internal,
                                                        .messageKey_  = "host.selection_reply_missing",
                                                        .safeDetails_ = {}});
        }
        if (!reply->result_) {
            return std::unexpected(std::move(reply->result_.error().error_));
        }
        return {};
    })};
    const bool closed = app::run_logged_host_operation(std::clog, Shutdown, [&] { return root.shutdown(); });
    if (!selected || !closed) {
        return EXIT_FAILURE;
    }
    if (!storage.saved_ || storage.saved_->item_ != selection.item_ || storage.saved_->track_ != source.track_) {
        std::cerr << "Final selection was not saved\n";
        return EXIT_FAILURE;
    }
    std::cout << domain::project_name() << ' ' << domain::project_version() << '\n';
    return EXIT_SUCCESS;
}
