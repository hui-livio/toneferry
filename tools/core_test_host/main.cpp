#include <cstdlib>

import std;
import toneferry.core.application;
import toneferry.core.audio;
import toneferry.core.domain;

namespace {

namespace app    = toneferry::core::application;
namespace audio  = toneferry::core::audio;
namespace domain = toneferry::core::domain;
using domain::SteadyTimePoint;

class MemorySource final : public app::ILocalTrackSource {
public:
    const domain::LocalAssetId asset{domain::Uuid::randomV4()};
    const domain::TrackId      track{domain::Uuid::randomV4()};

    [[nodiscard]] domain::Result<domain::TrackId> findTrack(domain::LocalAssetId requested,
                                                            const domain::OperationContext&) override {
        if (requested == asset) {
            return track;
        }
        return std::unexpected(domain::ServiceError{
            .code = domain::ErrorCode::NotFound, .messageKey = "host.asset_not_found", .safeDetails = {}});
    }
};

class MemoryCheckpointStore final : public app::IPlaybackCheckpointStore {
public:
    std::optional<app::PlaybackCheckpoint> saved;

    [[nodiscard]] app::Status save(app::PlaybackCheckpoint checkpoint, SteadyTimePoint) override {
        saved = std::move(checkpoint);
        return {};
    }
};

class HeadlessServices final : public app::ICompositionServices {
public:
    HeadlessServices(const app::PlayerService& player, app::IPlaybackCheckpointStore& storage)
        : player_(player), storage_(storage) {}
    [[nodiscard]] app::Status openStorage() override { return {}; }
    [[nodiscard]] app::Status startPluginWorker() override { return {}; }
    void notifyClosing() noexcept override {}
    [[nodiscard]] app::Status quiesceWork(SteadyTimePoint) noexcept override { return {}; }
    [[nodiscard]] domain::Result<app::PlaybackCheckpoint> capturePlaybackState(const audio::IAudioOutput& output,
                                                                               SteadyTimePoint) override {
        if (auto timing = output.queryTiming(); !timing) {
            return std::unexpected(std::move(timing.error()));
        }
        return app::PlaybackCheckpoint::capture(player_);
    }
    [[nodiscard]] app::Status savePlaybackState(app::PlaybackCheckpoint checkpoint, SteadyTimePoint deadline) override {
        return storage_.save(std::move(checkpoint), deadline);
    }
    [[nodiscard]] app::Status checkpointStorage(SteadyTimePoint) override { return {}; }
    void closeStorage() noexcept override {}
    void releasePlatform() noexcept override {}

private:
    const app::PlayerService&      player_;
    app::IPlaybackCheckpointStore& storage_;
};

} /* namespace */

int main() {
    using domain::Uuid;
    const auto roundTrips = [](const Uuid& uuid) { return Uuid::parse(uuid.toString()) == uuid; };
    if (!roundTrips(Uuid::randomV4()) || !roundTrips(Uuid::timeV7())) {
        std::cerr << "UUID backend failed round-trip validation\n";
        return EXIT_FAILURE;
    }

    MemorySource          source;
    MemoryCheckpointStore storage;
    app::PlayerService    player;
    app::CompositionRoot  root{std::make_unique<HeadlessServices>(player, storage), audio::makeNullAudioOutput()};
    app::PlaybackCommands commands{root, player, source};
    using enum app::HostOperation;
    if (!app::runLoggedHostOperation(std::clog, Start,
                                     [&] { return root.start(audio::PcmFormat{.sampleRate = 48000}); })) {
        return EXIT_FAILURE;
    }
    const app::SelectLocalItem     selection{source.asset, domain::QueueItemId{Uuid::randomV4()}};
    const domain::OperationContext context{.operationId  = domain::OperationId{Uuid::randomV4()},
                                           .deadline     = SteadyTimePoint::clock::now() + std::chrono::seconds{5},
                                           .cancellation = root.workCancellation().child(),
                                           .retryBudget  = {}};
    const bool selected = app::runLoggedHostOperation(std::clog, Dispatch, context.operationId, [&]() -> app::Status {
        std::optional<domain::TrackId> track;
        std::optional<app::Status>     lookup;
        auto                           admitted = root.post(
            app::WorkerDomain::Plugin, context,
            [&](const domain::OperationContext& operation, std::stop_token) -> app::Status {
                auto found = source.findTrack(selection.asset, operation);
                if (!found) {
                    return std::unexpected(std::move(found.error()));
                }
                track = *found;
                return {};
            },
            [&](domain::OperationId, app::Status result) noexcept { lookup = std::move(result); });
        if (!admitted) {
            return admitted;
        }
        while (!lookup) {
            static_cast<void>(root.deliverOne(true));
        }
        if (!*lookup) {
            return std::move(*lookup);
        }
        auto reply =
            commands.submit(app::PlayerCommand{app::LoadCommand{
                                .item = {.queueItem = selection.item, .track = *track, .durationMs = std::nullopt}}},
                            context);
        if (!reply.result) {
            return std::unexpected(std::move(reply.result.error().error));
        }
        return {};
    });
    const bool closed   = app::runLoggedHostOperation(std::clog, Shutdown, [&] { return root.shutdown(); });
    if (!selected || !closed) {
        return EXIT_FAILURE;
    }
    if (!storage.saved || storage.saved->item != selection.item || storage.saved->track != source.track) {
        std::cerr << "Final selection was not saved\n";
        return EXIT_FAILURE;
    }
    std::cout << domain::project_name() << ' ' << domain::project_version() << '\n';
    return EXIT_SUCCESS;
}
