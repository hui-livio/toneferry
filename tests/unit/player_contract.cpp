#include <catch2/catch_test_macros.hpp>

import std;
import toneferry.core.application;
import toneferry.core.domain;
import toneferry.test.player_clock_sample;

namespace {

namespace app    = toneferry::core::application;
namespace domain = toneferry::core::domain;
using toneferry::test::checkpointAt;
using toneferry::test::clockAt;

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
    REQUIRE_FALSE(snapshot.pipelineRetained);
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
    REQUIRE_FALSE(result->canSeek);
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
    REQUIRE_FALSE(result->canSeek);
}

TEST_CASE("player service rejects play without a loaded item", "[application][playback]") {
    app::PlayerService service;

    const auto result = service.handle(app::PlayCommand{});

    REQUIRE_FALSE(result.has_value());
    REQUIRE(result.error().error.code == domain::ErrorCode::InvalidState);
    REQUIRE(result.error().error.messageKey == "player.no_current_item");
    REQUIRE(result.error().snapshot.state == app::PlaybackState::Idle);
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
    const auto context   = service.eventContext();
    const auto resolving = service.handle(app::ResolutionStarted{.context = context});
    REQUIRE(resolving.has_value());
    const auto resolvingRevision = resolving->revision;
    REQUIRE(service.handle(app::ResolutionStarted{.context = context})->revision == resolvingRevision);
    REQUIRE(service.handle(app::BufferingStarted{.context = context})->state == app::PlaybackState::Buffering);
    const auto bufferingRevision = service.snapshot().revision;
    REQUIRE(service.handle(app::BufferingStarted{.context = context})->revision == bufferingRevision);
    REQUIRE(service.handle(app::PlaybackStarted{context, domain::SteadyTimePoint::clock::now(), 0})->state ==
            app::PlaybackState::Playing);
    REQUIRE(service
                .handle(app::PlaybackPaused{
                    context, std::nullopt, {app::RetainedOutput{}, app::DeviceInterruption{1, app::ResumeEpoch{0}}}
    })
                ->state == app::PlaybackState::Paused);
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
    auto stale       = service.eventContext();
    stale.generation = service.snapshot().generation - 1;

    const auto result = service.handle(app::BufferingStarted{.context = stale});

    REQUIRE(result.has_value());
    REQUIRE(result->revision == 1);
    REQUIRE(service.snapshot().state == app::PlaybackState::Resolving);
}

TEST_CASE("player service drops events from a cancelled operation", "[application][playback]") {
    app::PlayerService      service;
    const app::PlaybackItem item{
        .queueItem  = domain::QueueItemId{domain::Uuid::randomV4()},
        .track      = domain::TrackId{domain::Uuid::randomV4()},
        .durationMs = 180000,
    };

    REQUIRE(service.handle(app::LoadCommand{.item = item, .playImmediately = true}).has_value());
    auto                            context = service.eventContext();
    const domain::CancellationToken cancellation;
    context.cancellation = cancellation.observe();
    cancellation.cancel();

    const auto result = service.handle(app::BufferingStarted{.context = context});

    REQUIRE(result.has_value());
    REQUIRE(result->revision == service.snapshot().revision);
    REQUIRE(result->state == app::PlaybackState::Resolving);
}

TEST_CASE("player service drops events after their deadline", "[application][playback]") {
    app::PlayerService      service;
    const app::PlaybackItem item{
        .queueItem  = domain::QueueItemId{domain::Uuid::randomV4()},
        .track      = domain::TrackId{domain::Uuid::randomV4()},
        .durationMs = 180000,
    };

    REQUIRE(service.handle(app::LoadCommand{.item = item, .playImmediately = true}).has_value());
    auto context     = service.eventContext();
    context.deadline = domain::SteadyTimePoint::min();

    const auto result = service.handle(app::BufferingStarted{.context = context});

    REQUIRE(result.has_value());
    REQUIRE(result->revision == service.snapshot().revision);
    REQUIRE(result->state == app::PlaybackState::Resolving);
}

TEST_CASE("player service keeps a paused pipeline on play and makes pause idempotent", "[application][playback]") {
    app::PlayerService      service;
    const app::PlaybackItem item{
        .queueItem  = domain::QueueItemId{domain::Uuid::randomV4()},
        .track      = domain::TrackId{domain::Uuid::randomV4()},
        .durationMs = 180000,
    };

    REQUIRE(service.handle(app::LoadCommand{.item = item, .playImmediately = true}).has_value());
    const auto context = service.eventContext();
    REQUIRE(service.handle(app::BufferingStarted{.context = context}).has_value());
    REQUIRE(service.handle(app::PlaybackStarted{context, domain::SteadyTimePoint::clock::now(), 0})->state ==
            app::PlaybackState::Playing);
    REQUIRE(service.handle(app::PauseCommand{})->state == app::PlaybackState::Paused);
    REQUIRE(service.snapshot().pipelineRetained);
    const auto revision = service.snapshot().revision;
    REQUIRE(service.handle(app::PauseCommand{})->revision == revision);
    const auto request = service.snapshot().pendingPauseRequest;
    REQUIRE(request);
    REQUIRE(service.handle(app::PlaybackPaused{context, *request, {app::RetainedOutput{}}}));
    REQUIRE(service.handle(app::PlayCommand{})->state == app::PlaybackState::Playing);
    REQUIRE(service.snapshot().session == context.session);
    REQUIRE(service.snapshot().generation == context.generation);
    REQUIRE(service.handle(app::StopCommand{})->generation == context.generation + 1);
}

TEST_CASE("player service creates a fresh cancellation scope when restarting", "[application][playback]") {
    app::PlayerService      service;
    const app::PlaybackItem item{
        .queueItem  = domain::QueueItemId{domain::Uuid::randomV4()},
        .track      = domain::TrackId{domain::Uuid::randomV4()},
        .durationMs = 180000,
    };

    REQUIRE(service.handle(app::LoadCommand{.item = item, .playImmediately = true}).has_value());
    const auto first = service.eventContext();
    REQUIRE(service.handle(app::BufferingStarted{.context = first}).has_value());
    const app::PlaybackStarted started{first, domain::SteadyTimePoint::clock::now(), 0};
    REQUIRE(service.handle(started).has_value());
    REQUIRE(service
                .handle(app::PlaybackPaused{
                    first,
                    std::nullopt,
                    {app::ReleasedOutput{checkpointAt(started, domain::SteadyTimePoint::clock::now(), 0)},
                               app::DeviceInterruption{1, app::ResumeEpoch{0}}}
    })
                .has_value());

    const auto resumed = service.handle(app::ResumeCommand{});

    REQUIRE(resumed.has_value());
    REQUIRE(resumed->state == app::PlaybackState::Resolving);
    const auto second = service.eventContext();
    REQUIRE(second.operation != first.operation);
    REQUIRE_FALSE(second.cancellation.isCancelled());
    REQUIRE(service.handle(app::BufferingStarted{.context = second})->state == app::PlaybackState::Buffering);
}

TEST_CASE("player service can play again after stop with a new cancellation scope", "[application][playback]") {
    app::PlayerService      service;
    const app::PlaybackItem item{
        .queueItem  = domain::QueueItemId{domain::Uuid::randomV4()},
        .track      = domain::TrackId{domain::Uuid::randomV4()},
        .durationMs = 180000,
    };

    REQUIRE(service.handle(app::LoadCommand{.item = item, .playImmediately = true}).has_value());
    const auto first = service.eventContext();
    REQUIRE(service.handle(app::StopCommand{}).has_value());

    const auto restarted = service.handle(app::PlayCommand{});

    REQUIRE(restarted.has_value());
    REQUIRE(restarted->state == app::PlaybackState::Resolving);
    const auto second = service.eventContext();
    REQUIRE(second.operation != first.operation);
    REQUIRE_FALSE(second.cancellation.isCancelled());
    REQUIRE(service.handle(app::BufferingStarted{.context = second})->state == app::PlaybackState::Buffering);
}

TEST_CASE("player service resumes a released paused pipeline by resolving a new session", "[application][playback]") {
    app::PlayerService      service;
    const app::PlaybackItem item{
        .queueItem  = domain::QueueItemId{domain::Uuid::randomV4()},
        .track      = domain::TrackId{domain::Uuid::randomV4()},
        .durationMs = 180000,
    };

    REQUIRE(service.handle(app::LoadCommand{.item = item, .playImmediately = true}).has_value());
    const auto context = service.eventContext();
    REQUIRE(service.handle(app::BufferingStarted{.context = context}).has_value());
    const app::PlaybackStarted started{context, domain::SteadyTimePoint::clock::now(), 0};
    REQUIRE(service.handle(started).has_value());
    REQUIRE(service
                .handle(app::PlaybackPaused{
                    context,
                    std::nullopt,
                    {app::ReleasedOutput{checkpointAt(started, domain::SteadyTimePoint::clock::now(), 0)},
                               app::DeviceInterruption{1, app::ResumeEpoch{0}}}
    })
                .has_value());
    REQUIRE(service.snapshot().state == app::PlaybackState::Paused);
    REQUIRE_FALSE(service.snapshot().pipelineRetained);
    REQUIRE_FALSE(service.snapshot().session.has_value());

    const auto resumed = service.handle(app::ResumeCommand{});

    REQUIRE(resumed.has_value());
    REQUIRE(resumed->state == app::PlaybackState::Resolving);
    REQUIRE(resumed->session.has_value());
    REQUIRE(resumed->generation > context.generation);
}

TEST_CASE("an early ordinary output start waits for buffering without a redelivery", "[application][playback]") {
    app::PlayerService      service;
    const app::PlaybackItem item{
        .queueItem  = domain::QueueItemId{domain::Uuid::randomV4()},
        .track      = domain::TrackId{domain::Uuid::randomV4()},
        .durationMs = 180000,
    };

    REQUIRE(service.handle(app::LoadCommand{.item = item, .playImmediately = true}).has_value());
    const auto context = service.eventContext();

    const auto                 before = service.snapshot();
    const app::PlaybackStarted started{context, domain::SteadyTimePoint::clock::now(), 0};
    const auto                 early = service.handle(started);
    REQUIRE(early);
    CHECK(early->revision == before.revision);
    CHECK(early->state == app::PlaybackState::Resolving);
    REQUIRE(service.handle(app::BufferingStarted{context})->state == app::PlaybackState::Playing);
    CHECK(service.handle(started)->revision == before.revision + 1);
}

TEST_CASE("player service does not reset generation when loading a replacement item", "[application][playback]") {
    app::PlayerService      service;
    const app::PlaybackItem first{
        .queueItem  = domain::QueueItemId{domain::Uuid::randomV4()},
        .track      = domain::TrackId{domain::Uuid::randomV4()},
        .durationMs = 180000,
    };
    const app::PlaybackItem second{
        .queueItem  = domain::QueueItemId{domain::Uuid::randomV4()},
        .track      = domain::TrackId{domain::Uuid::randomV4()},
        .durationMs = 240000,
    };

    REQUIRE(service.handle(app::LoadCommand{.item = first, .playImmediately = true}).has_value());
    const auto firstGeneration = service.snapshot().generation;
    const auto result          = service.handle(app::LoadCommand{.item = second, .playImmediately = false});

    REQUIRE(result.has_value());
    REQUIRE(result->generation > firstGeneration);
    REQUIRE(result->state == app::PlaybackState::Stopped);
    REQUIRE_FALSE(result->session.has_value());
}

TEST_CASE("player service changes intent during preparation without restarting the session",
          "[application][playback]") {
    app::PlayerService      service;
    const app::PlaybackItem item{
        .queueItem  = domain::QueueItemId{domain::Uuid::randomV4()},
        .track      = domain::TrackId{domain::Uuid::randomV4()},
        .durationMs = 180000,
    };

    REQUIRE(service.handle(app::LoadCommand{.item = item, .playImmediately = true}).has_value());
    const auto session = service.snapshot().session;
    REQUIRE(service.handle(app::PauseCommand{})->intent == app::PlaybackIntent::Pause);
    const auto revision = service.snapshot().revision;
    const auto resumed  = service.handle(app::ResumeCommand{});

    REQUIRE(resumed->state == app::PlaybackState::Resolving);
    REQUIRE(resumed->intent == app::PlaybackIntent::Play);
    REQUIRE(resumed->session == session);
    REQUIRE(resumed->generation == 1);
    REQUIRE(resumed->revision > revision);
}

TEST_CASE("player service reports play capability for active states", "[application][playback]") {
    app::PlayerService      service;
    const app::PlaybackItem item{
        .queueItem  = domain::QueueItemId{domain::Uuid::randomV4()},
        .track      = domain::TrackId{domain::Uuid::randomV4()},
        .durationMs = 180000,
    };

    REQUIRE(service.handle(app::LoadCommand{.item = item, .playImmediately = true})->canPlay);
    const auto context = service.eventContext();
    REQUIRE(service.handle(app::BufferingStarted{.context = context}).has_value());
    REQUIRE(service.handle(app::PlaybackStarted{context, domain::SteadyTimePoint::clock::now(), 0})->canPlay);
    const app::PlaybackEnded end{context,
                                 app::DrainedOutput{clockAt(context, domain::SteadyTimePoint::clock::now(), 0, 0)}};
    REQUIRE(service.handle(end));
    REQUIRE(service.snapshot().state == app::PlaybackState::Stopped);
    REQUIRE(service.snapshot().canPlay);
    REQUIRE_FALSE(service.snapshot().session.has_value());
    REQUIRE(service.snapshot().positionMs == 0);
    REQUIRE(service.snapshot().generation == context.generation + 1);
    const auto stale = service.handle(end);
    REQUIRE(stale.has_value());
    REQUIRE(stale->state == app::PlaybackState::Stopped);
    REQUIRE(stale->generation == context.generation + 1);
}

TEST_CASE("player service retries a failed session with a new generation", "[application][playback]") {
    app::PlayerService      service;
    const app::PlaybackItem item{
        .queueItem  = domain::QueueItemId{domain::Uuid::randomV4()},
        .track      = domain::TrackId{domain::Uuid::randomV4()},
        .durationMs = 180000,
    };

    REQUIRE(service.handle(app::LoadCommand{.item = item, .playImmediately = true}).has_value());
    const auto session = service.snapshot().session;
    REQUIRE(session.has_value());
    const auto                 context = service.eventContext();
    const domain::ServiceError failure{
        .code = domain::ErrorCode::DecodeFailed, .messageKey = "player.decode_failed", .safeDetails = {}};
    REQUIRE(service.handle(app::PlaybackFailed{.context = context, .failure = {.error = failure}})->state ==
            app::PlaybackState::Failed);

    const auto retry = service.handle(app::PlayCommand{});

    REQUIRE(retry.has_value());
    REQUIRE(retry->state == app::PlaybackState::Resolving);
    REQUIRE(retry->session == session);
    REQUIRE(retry->generation == 2);
    REQUIRE_FALSE(retry->error.has_value());
}

TEST_CASE("player service rejects seek while stopped", "[application][playback]") {
    app::PlayerService      service;
    const app::PlaybackItem item{
        .queueItem  = domain::QueueItemId{domain::Uuid::randomV4()},
        .track      = domain::TrackId{domain::Uuid::randomV4()},
        .durationMs = 180000,
        .source     = app::PlaybackSource{domain::SourceId{domain::Uuid::randomV4()}, true},
    };

    REQUIRE(service.handle(app::LoadCommand{.item = item, .playImmediately = false}).has_value());
    const auto result = service.handle(app::SeekCommand{.positionMs = 1000});

    REQUIRE_FALSE(result.has_value());
    REQUIRE(result.error().error.messageKey == "player.seek_unavailable");
    REQUIRE(service.snapshot().state == app::PlaybackState::Stopped);
}

TEST_CASE("player service clamps seek beyond a known duration to the track end", "[application][playback]") {
    app::PlayerService      service;
    const app::PlaybackItem item{
        .queueItem  = domain::QueueItemId{domain::Uuid::randomV4()},
        .track      = domain::TrackId{domain::Uuid::randomV4()},
        .durationMs = 180000,
        .source     = app::PlaybackSource{domain::SourceId{domain::Uuid::randomV4()}, true},
    };

    REQUIRE(service.handle(app::LoadCommand{.item = item, .playImmediately = true}).has_value());
    const auto context = service.eventContext();
    REQUIRE(service.handle(app::BufferingStarted{.context = context}).has_value());

    const auto result = service.handle(app::SeekCommand{.positionMs = 200000});

    REQUIRE(result.has_value());
    REQUIRE(result->positionMs == 180000);
    REQUIRE(result->state == app::PlaybackState::Seeking);
}

TEST_CASE("player service advances generation when seek invalidates a retained pipeline", "[application][playback]") {
    app::PlayerService      service;
    const app::PlaybackItem item{
        .queueItem  = domain::QueueItemId{domain::Uuid::randomV4()},
        .track      = domain::TrackId{domain::Uuid::randomV4()},
        .durationMs = 180000,
        .source     = app::PlaybackSource{domain::SourceId{domain::Uuid::randomV4()}, true},
    };

    REQUIRE(service.handle(app::LoadCommand{.item = item, .playImmediately = true}).has_value());
    const auto context = service.eventContext();
    REQUIRE(service.handle(app::BufferingStarted{.context = context}).has_value());
    REQUIRE(service.handle(app::PlaybackStarted{context, domain::SteadyTimePoint::clock::now(), 0}).has_value());

    const auto result = service.handle(app::SeekCommand{.positionMs = 1200});

    REQUIRE(result.has_value());
    REQUIRE(result->state == app::PlaybackState::Seeking);
    REQUIRE(result->session == context.session);
    REQUIRE(result->generation == context.generation + 1);
    const auto stale = service.handle(
        app::PlaybackEnded{context, app::DrainedOutput{clockAt(context, domain::SteadyTimePoint::clock::now(), 0, 0)}});
    REQUIRE(stale.has_value());
    REQUIRE(stale->state == app::PlaybackState::Seeking);
    REQUIRE(stale->revision == result->revision);
}

TEST_CASE("player service seeks a retained paused pipeline with a new generation", "[application][playback]") {
    app::PlayerService      service;
    const app::PlaybackItem item{
        .queueItem  = domain::QueueItemId{domain::Uuid::randomV4()},
        .track      = domain::TrackId{domain::Uuid::randomV4()},
        .durationMs = 180000,
        .source     = app::PlaybackSource{domain::SourceId{domain::Uuid::randomV4()}, true},
    };

    REQUIRE(service.handle(app::LoadCommand{.item = item, .playImmediately = true}).has_value());
    const auto context = service.eventContext();
    REQUIRE(service.handle(app::BufferingStarted{.context = context}).has_value());
    REQUIRE(service.handle(app::PlaybackStarted{context, domain::SteadyTimePoint::clock::now(), 0}).has_value());
    REQUIRE(service.handle(app::PauseCommand{})->state == app::PlaybackState::Paused);
    const auto result = service.handle(app::SeekCommand{.positionMs = 1200});

    REQUIRE(result.has_value());
    REQUIRE(result->state == app::PlaybackState::Seeking);
    REQUIRE(result->generation == context.generation + 1);
}

TEST_CASE("player service returns the current snapshot for invalid duration input", "[application][playback]") {
    app::PlayerService      service;
    const app::PlaybackItem item{
        .queueItem  = domain::QueueItemId{domain::Uuid::randomV4()},
        .track      = domain::TrackId{domain::Uuid::randomV4()},
        .durationMs = 0,
    };

    const auto result = service.handle(app::LoadCommand{.item = item, .playImmediately = false});

    REQUIRE_FALSE(result.has_value());
    REQUIRE(result.error().error.code == domain::ErrorCode::InvalidArgument);
    const auto& rejected = result.error().snapshot;
    const auto& current  = service.snapshot();
    REQUIRE(rejected.revision == current.revision);
    REQUIRE(rejected.session == current.session);
    REQUIRE(rejected.generation == current.generation);
    REQUIRE(rejected.state == current.state);
    REQUIRE(rejected.intent == current.intent);
    REQUIRE(rejected.currentItem == current.currentItem);
    REQUIRE(rejected.track == current.track);
    REQUIRE(rejected.source == current.source);
    REQUIRE(rejected.positionMs == current.positionMs);
    REQUIRE(rejected.durationMs == current.durationMs);
    REQUIRE(rejected.bufferedMs == current.bufferedMs);
    REQUIRE(rejected.volume == current.volume);
    REQUIRE(rejected.muted == current.muted);
    REQUIRE(rejected.canPlay == current.canPlay);
    REQUIRE(rejected.canSeek == current.canSeek);
    REQUIRE(rejected.canGoNext == current.canGoNext);
    REQUIRE(rejected.canGoPrevious == current.canGoPrevious);
    REQUIRE(rejected.userInitiated == current.userInitiated);
    REQUIRE_FALSE(rejected.error.has_value());
    REQUIRE_FALSE(current.error.has_value());
}

} /* namespace */
