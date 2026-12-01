#include "toneferry/core/application/player_contract.hpp"

#include <catch2/catch_test_macros.hpp>

namespace {

namespace app    = toneferry::core::application;
namespace domain = toneferry::core::domain;

TEST_CASE("player contract starts idle with a stable empty snapshot", "[application][playback]") {
    const auto snapshot = app::PlaybackSnapshot::idle();

    REQUIRE(snapshot.revision == 0);
    REQUIRE_FALSE(snapshot.session.has_value());
    REQUIRE(snapshot.generation == 0);
    REQUIRE(snapshot.state == app::PlaybackState::Idle);
    REQUIRE(snapshot.intent == app::PlaybackIntent::Pause);
    REQUIRE_FALSE(snapshot.currentItem.has_value());
    REQUIRE_FALSE(snapshot.track.has_value());
    REQUIRE(snapshot.positionMs == 0);
    REQUIRE_FALSE(snapshot.durationMs.has_value());
    REQUIRE(snapshot.bufferedMs == 0);
    REQUIRE(snapshot.volume == 1.0F);
    REQUIRE_FALSE(snapshot.muted);
    REQUIRE_FALSE(snapshot.canPlay);
    REQUIRE_FALSE(snapshot.canSeek);
    REQUIRE_FALSE(snapshot.canGoNext);
    REQUIRE_FALSE(snapshot.canGoPrevious);
    REQUIRE_FALSE(snapshot.userInitiated);
    REQUIRE_FALSE(snapshot.error.has_value());
}

TEST_CASE("player commands carry only stable value types", "[application][playback]") {
    const auto item = app::PlaybackItem{
        .queueItem  = domain::QueueItemId{domain::Uuid::randomV4()},
        .track      = domain::TrackId{domain::Uuid::randomV4()},
        .durationMs = 180000,
    };

    const app::PlayerCommand command = app::LoadCommand{.item = item, .playImmediately = true};
    REQUIRE(std::holds_alternative<app::LoadCommand>(command));
    REQUIRE(std::get<app::LoadCommand>(command).item.track == item.track);

    const app::PlayerCommand seek = app::SeekCommand{.positionMs = 1200};
    REQUIRE(std::holds_alternative<app::SeekCommand>(seek));
    REQUIRE(std::get<app::SeekCommand>(seek).positionMs == 1200);
}

TEST_CASE("player service loads one item without starting playback", "[application][playback]") {
    app::PlayerService      service;
    const app::PlaybackItem item{
        .queueItem  = domain::QueueItemId{domain::Uuid::randomV4()},
        .track      = domain::TrackId{domain::Uuid::randomV4()},
        .durationMs = 180000,
    };

    const auto result = service.handle(app::LoadCommand{.item = item, .playImmediately = false});

    REQUIRE(result.has_value());
    REQUIRE(result->state == app::PlaybackState::Stopped);
    REQUIRE(result->intent == app::PlaybackIntent::Pause);
    REQUIRE(result->currentItem == item.queueItem);
    REQUIRE(result->track == item.track);
    REQUIRE(result->durationMs == item.durationMs);
    REQUIRE(result->canPlay);
    REQUIRE(result->canSeek);
    REQUIRE_FALSE(result->session.has_value());
}

TEST_CASE("player service starts resolving when an item is loaded for immediate playback", "[application][playback]") {
    app::PlayerService      service;
    const app::PlaybackItem item{
        .queueItem  = domain::QueueItemId{domain::Uuid::randomV4()},
        .track      = domain::TrackId{domain::Uuid::randomV4()},
        .durationMs = 180000,
    };

    const auto result = service.handle(app::LoadCommand{.item = item, .playImmediately = true});

    REQUIRE(result.has_value());
    REQUIRE(result->state == app::PlaybackState::Resolving);
    REQUIRE(result->intent == app::PlaybackIntent::Play);
    REQUIRE(result->session.has_value());
    REQUIRE(result->generation == 1);
    REQUIRE(result->userInitiated);
}

TEST_CASE("player service rejects play without a loaded item", "[application][playback]") {
    app::PlayerService service;

    const auto result = service.handle(app::PlayCommand{});

    REQUIRE_FALSE(result.has_value());
    REQUIRE(result.error().code == domain::ErrorCode::InvalidState);
    REQUIRE(result.error().messageKey == "player.no_current_item");
    REQUIRE(service.snapshot().state == app::PlaybackState::Idle);
}

TEST_CASE("player service follows resolution and output events", "[application][playback]") {
    app::PlayerService      service;
    const app::PlaybackItem item{
        .queueItem  = domain::QueueItemId{domain::Uuid::randomV4()},
        .track      = domain::TrackId{domain::Uuid::randomV4()},
        .durationMs = 180000,
    };

    REQUIRE(service.handle(app::LoadCommand{.item = item, .playImmediately = true}).has_value());
    const auto                      session = *service.snapshot().session;
    const app::PlaybackEventContext context{.session = session, .generation = 1};
    REQUIRE(service.handle(app::ResolutionStarted{.context = context}).has_value());
    REQUIRE(service.handle(app::BufferingStarted{.context = context})->state == app::PlaybackState::Buffering);
    REQUIRE(service.handle(app::PlaybackStarted{.context = context})->state == app::PlaybackState::Playing);
    REQUIRE(service.handle(app::PlaybackPaused{.context = context})->state == app::PlaybackState::Paused);
    REQUIRE(service.handle(app::PlaybackStopped{.context = context})->state == app::PlaybackState::Stopped);
}

TEST_CASE("player service drops events from an older playback generation", "[application][playback]") {
    app::PlayerService      service;
    const app::PlaybackItem item{
        .queueItem  = domain::QueueItemId{domain::Uuid::randomV4()},
        .track      = domain::TrackId{domain::Uuid::randomV4()},
        .durationMs = 180000,
    };

    REQUIRE(service.handle(app::LoadCommand{.item = item, .playImmediately = true}).has_value());
    const app::PlaybackEventContext stale{
        .session    = *service.snapshot().session,
        .generation = service.snapshot().generation - 1,
    };

    const auto result = service.handle(app::BufferingStarted{.context = stale});

    REQUIRE_FALSE(result.has_value());
    REQUIRE(result.error().messageKey == "player.stale_buffering");
    REQUIRE(service.snapshot().state == app::PlaybackState::Resolving);
}

}  // namespace
