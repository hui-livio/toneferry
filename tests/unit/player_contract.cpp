#include <catch2/catch_test_macros.hpp>

import std;
import ToneFerry.Core.Application;
import ToneFerry.Core.Domain;
import ToneFerry.Test.PlayerClockSample;

namespace {

namespace app    = tone_ferry::core::application;
namespace domain = tone_ferry::core::domain;
using tone_ferry::test::checkpoint_at;
using tone_ferry::test::clock_at;

TEST_CASE("player contract starts idle with a stable empty snapshot", "[application][playback]") {
    const auto snapshot = app::PlaybackSnapshot::idle();

    REQUIRE(snapshot.revision_ == 0);
    REQUIRE_FALSE(snapshot.session_.has_value());
    REQUIRE(snapshot.generation_ == 0);
    REQUIRE(snapshot.state_ == app::PlaybackState::Idle);
    REQUIRE(snapshot.intent_ == app::PlaybackIntent::Pause);
    REQUIRE_FALSE(snapshot.currentItem_.has_value());
    REQUIRE_FALSE(snapshot.track_.has_value());
    REQUIRE(snapshot.positionMs_ == 0);
    REQUIRE_FALSE(snapshot.durationMs_.has_value());
    REQUIRE(snapshot.bufferedMs_ == 0);
    REQUIRE(snapshot.volume_ == 1.0F);
    REQUIRE_FALSE(snapshot.muted_);
    REQUIRE_FALSE(snapshot.pipelineRetained_);
    REQUIRE_FALSE(snapshot.canPlay_);
    REQUIRE_FALSE(snapshot.canSeek_);
    REQUIRE_FALSE(snapshot.canGoNext_);
    REQUIRE_FALSE(snapshot.canGoPrevious_);
    REQUIRE_FALSE(snapshot.userInitiated_);
    REQUIRE_FALSE(snapshot.error_.has_value());
}

TEST_CASE("player commands carry only stable value types", "[application][playback]") {
    const auto item = app::PlaybackItem{
        .queueItem_  = domain::QueueItemId{domain::Uuid::random_v4()},
        .track_      = domain::TrackId{domain::Uuid::random_v4()},
        .durationMs_ = 180000,
    };

    const app::PlayerCommand command = app::LoadCommand{.item_ = item, .playImmediately_ = true};
    REQUIRE(std::holds_alternative<app::LoadCommand>(command));
    REQUIRE(std::get<app::LoadCommand>(command).item_.track_ == item.track_);

    const app::PlayerCommand seek = app::SeekCommand{.positionMs_ = 1200};
    REQUIRE(std::holds_alternative<app::SeekCommand>(seek));
    REQUIRE(std::get<app::SeekCommand>(seek).positionMs_ == 1200);
}

TEST_CASE("player service loads one item without starting playback", "[application][playback]") {
    app::PlayerService      service;
    const app::PlaybackItem item{
        .queueItem_  = domain::QueueItemId{domain::Uuid::random_v4()},
        .track_      = domain::TrackId{domain::Uuid::random_v4()},
        .durationMs_ = 180000,
    };

    const auto result = service.handle(app::LoadCommand{.item_ = item, .playImmediately_ = false});

    REQUIRE(result.has_value());
    REQUIRE(result->state_ == app::PlaybackState::Stopped);
    REQUIRE(result->intent_ == app::PlaybackIntent::Pause);
    REQUIRE(result->currentItem_ == item.queueItem_);
    REQUIRE(result->track_ == item.track_);
    REQUIRE(result->durationMs_ == item.durationMs_);
    REQUIRE(result->canPlay_);
    REQUIRE_FALSE(result->canSeek_);
    REQUIRE_FALSE(result->session_.has_value());
}

TEST_CASE("player service starts resolving when an item is loaded for immediate playback", "[application][playback]") {
    app::PlayerService      service;
    const app::PlaybackItem item{
        .queueItem_  = domain::QueueItemId{domain::Uuid::random_v4()},
        .track_      = domain::TrackId{domain::Uuid::random_v4()},
        .durationMs_ = 180000,
    };

    const auto result = service.handle(app::LoadCommand{.item_ = item, .playImmediately_ = true});

    REQUIRE(result.has_value());
    REQUIRE(result->state_ == app::PlaybackState::Resolving);
    REQUIRE(result->intent_ == app::PlaybackIntent::Play);
    REQUIRE(result->session_.has_value());
    REQUIRE(result->generation_ == 1);
    REQUIRE(result->userInitiated_);
    REQUIRE_FALSE(result->canSeek_);
}

TEST_CASE("player service rejects play without a loaded item", "[application][playback]") {
    app::PlayerService service;

    const auto result = service.handle(app::PlayCommand{});

    REQUIRE_FALSE(result.has_value());
    REQUIRE(result.error().error_.code_ == domain::ErrorCode::InvalidState);
    REQUIRE(result.error().error_.messageKey_ == "player.no_current_item");
    REQUIRE(result.error().snapshot_.state_ == app::PlaybackState::Idle);
    REQUIRE(service.snapshot().state_ == app::PlaybackState::Idle);
}

TEST_CASE("player service follows resolution and output events", "[application][playback]") {
    app::PlayerService      service;
    const app::PlaybackItem item{
        .queueItem_  = domain::QueueItemId{domain::Uuid::random_v4()},
        .track_      = domain::TrackId{domain::Uuid::random_v4()},
        .durationMs_ = 180000,
    };

    REQUIRE(service.handle(app::LoadCommand{.item_ = item, .playImmediately_ = true}).has_value());
    const auto context   = service.event_context();
    const auto resolving = service.handle(app::ResolutionStarted{.context_ = context});
    REQUIRE(resolving.has_value());
    const auto resolvingRevision = resolving->revision_;
    REQUIRE(service.handle(app::ResolutionStarted{.context_ = context})->revision_ == resolvingRevision);
    REQUIRE(service.handle(app::BufferingStarted{.context_ = context})->state_ == app::PlaybackState::Buffering);
    const auto bufferingRevision = service.snapshot().revision_;
    REQUIRE(service.handle(app::BufferingStarted{.context_ = context})->revision_ == bufferingRevision);
    REQUIRE(service.handle(app::PlaybackStarted{context, domain::SteadyTimePoint::clock::now(), 0})->state_ ==
            app::PlaybackState::Playing);
    REQUIRE(service
                .handle(app::PlaybackPaused{
                    context, std::nullopt, {app::RetainedOutput{}, app::DeviceInterruption{1, app::ResumeEpoch{0}}}
    })
                ->state_ == app::PlaybackState::Paused);
    REQUIRE(service.handle(app::PlaybackStopped{.context_ = context})->state_ == app::PlaybackState::Stopped);
}

TEST_CASE("player service drops events from an older playback generation", "[application][playback]") {
    app::PlayerService      service;
    const app::PlaybackItem item{
        .queueItem_  = domain::QueueItemId{domain::Uuid::random_v4()},
        .track_      = domain::TrackId{domain::Uuid::random_v4()},
        .durationMs_ = 180000,
    };

    REQUIRE(service.handle(app::LoadCommand{.item_ = item, .playImmediately_ = true}).has_value());
    auto stale        = service.event_context();
    stale.generation_ = service.snapshot().generation_ - 1;

    const auto result = service.handle(app::BufferingStarted{.context_ = stale});

    REQUIRE(result.has_value());
    REQUIRE(result->revision_ == 1);
    REQUIRE(service.snapshot().state_ == app::PlaybackState::Resolving);
}

TEST_CASE("player service drops events from a cancelled operation", "[application][playback]") {
    app::PlayerService      service;
    const app::PlaybackItem item{
        .queueItem_  = domain::QueueItemId{domain::Uuid::random_v4()},
        .track_      = domain::TrackId{domain::Uuid::random_v4()},
        .durationMs_ = 180000,
    };

    REQUIRE(service.handle(app::LoadCommand{.item_ = item, .playImmediately_ = true}).has_value());
    auto                            context = service.event_context();
    const domain::CancellationToken cancellation;
    context.cancellation_ = cancellation.observe();
    cancellation.cancel();

    const auto result = service.handle(app::BufferingStarted{.context_ = context});

    REQUIRE(result.has_value());
    REQUIRE(result->revision_ == service.snapshot().revision_);
    REQUIRE(result->state_ == app::PlaybackState::Resolving);
}

TEST_CASE("player service drops events after their deadline", "[application][playback]") {
    app::PlayerService      service;
    const app::PlaybackItem item{
        .queueItem_  = domain::QueueItemId{domain::Uuid::random_v4()},
        .track_      = domain::TrackId{domain::Uuid::random_v4()},
        .durationMs_ = 180000,
    };

    REQUIRE(service.handle(app::LoadCommand{.item_ = item, .playImmediately_ = true}).has_value());
    auto context      = service.event_context();
    context.deadline_ = domain::SteadyTimePoint::min();

    const auto result = service.handle(app::BufferingStarted{.context_ = context});

    REQUIRE(result.has_value());
    REQUIRE(result->revision_ == service.snapshot().revision_);
    REQUIRE(result->state_ == app::PlaybackState::Resolving);
}

TEST_CASE("player service keeps a paused pipeline on play and makes pause idempotent", "[application][playback]") {
    app::PlayerService      service;
    const app::PlaybackItem item{
        .queueItem_  = domain::QueueItemId{domain::Uuid::random_v4()},
        .track_      = domain::TrackId{domain::Uuid::random_v4()},
        .durationMs_ = 180000,
    };

    REQUIRE(service.handle(app::LoadCommand{.item_ = item, .playImmediately_ = true}).has_value());
    const auto context = service.event_context();
    REQUIRE(service.handle(app::BufferingStarted{.context_ = context}).has_value());
    REQUIRE(service.handle(app::PlaybackStarted{context, domain::SteadyTimePoint::clock::now(), 0})->state_ ==
            app::PlaybackState::Playing);
    REQUIRE(service.handle(app::PauseCommand{})->state_ == app::PlaybackState::Paused);
    REQUIRE(service.snapshot().pipelineRetained_);
    const auto revision = service.snapshot().revision_;
    REQUIRE(service.handle(app::PauseCommand{})->revision_ == revision);
    const auto request = service.snapshot().pendingPauseRequest_;
    REQUIRE(request);
    REQUIRE(service.handle(app::PlaybackPaused{context, *request, {app::RetainedOutput{}}}));
    REQUIRE(service.handle(app::PlayCommand{})->state_ == app::PlaybackState::Playing);
    REQUIRE(service.snapshot().session_ == context.session_);
    REQUIRE(service.snapshot().generation_ == context.generation_);
    REQUIRE(service.handle(app::StopCommand{})->generation_ == context.generation_ + 1);
}

TEST_CASE("player service creates a fresh cancellation scope when restarting", "[application][playback]") {
    app::PlayerService      service;
    const app::PlaybackItem item{
        .queueItem_  = domain::QueueItemId{domain::Uuid::random_v4()},
        .track_      = domain::TrackId{domain::Uuid::random_v4()},
        .durationMs_ = 180000,
    };

    REQUIRE(service.handle(app::LoadCommand{.item_ = item, .playImmediately_ = true}).has_value());
    const auto first = service.event_context();
    REQUIRE(service.handle(app::BufferingStarted{.context_ = first}).has_value());
    const app::PlaybackStarted started{first, domain::SteadyTimePoint::clock::now(), 0};
    REQUIRE(service.handle(started).has_value());
    REQUIRE(service
                .handle(app::PlaybackPaused{
                    first,
                    std::nullopt,
                    {app::ReleasedOutput{checkpoint_at(started, domain::SteadyTimePoint::clock::now(), 0)},
                               app::DeviceInterruption{1, app::ResumeEpoch{0}}}
    })
                .has_value());

    const auto resumed = service.handle(app::ResumeCommand{});

    REQUIRE(resumed.has_value());
    REQUIRE(resumed->state_ == app::PlaybackState::Resolving);
    const auto second = service.event_context();
    REQUIRE(second.operation_ != first.operation_);
    REQUIRE_FALSE(second.cancellation_.is_cancelled());
    REQUIRE(service.handle(app::BufferingStarted{.context_ = second})->state_ == app::PlaybackState::Buffering);
}

TEST_CASE("player service can play again after stop with a new cancellation scope", "[application][playback]") {
    app::PlayerService      service;
    const app::PlaybackItem item{
        .queueItem_  = domain::QueueItemId{domain::Uuid::random_v4()},
        .track_      = domain::TrackId{domain::Uuid::random_v4()},
        .durationMs_ = 180000,
    };

    REQUIRE(service.handle(app::LoadCommand{.item_ = item, .playImmediately_ = true}).has_value());
    const auto first = service.event_context();
    REQUIRE(service.handle(app::StopCommand{}).has_value());

    const auto restarted = service.handle(app::PlayCommand{});

    REQUIRE(restarted.has_value());
    REQUIRE(restarted->state_ == app::PlaybackState::Resolving);
    const auto second = service.event_context();
    REQUIRE(second.operation_ != first.operation_);
    REQUIRE_FALSE(second.cancellation_.is_cancelled());
    REQUIRE(service.handle(app::BufferingStarted{.context_ = second})->state_ == app::PlaybackState::Buffering);
}

TEST_CASE("player service resumes a released paused pipeline by resolving a new session", "[application][playback]") {
    app::PlayerService      service;
    const app::PlaybackItem item{
        .queueItem_  = domain::QueueItemId{domain::Uuid::random_v4()},
        .track_      = domain::TrackId{domain::Uuid::random_v4()},
        .durationMs_ = 180000,
    };

    REQUIRE(service.handle(app::LoadCommand{.item_ = item, .playImmediately_ = true}).has_value());
    const auto context = service.event_context();
    REQUIRE(service.handle(app::BufferingStarted{.context_ = context}).has_value());
    const app::PlaybackStarted started{context, domain::SteadyTimePoint::clock::now(), 0};
    REQUIRE(service.handle(started).has_value());
    REQUIRE(service
                .handle(app::PlaybackPaused{
                    context,
                    std::nullopt,
                    {app::ReleasedOutput{checkpoint_at(started, domain::SteadyTimePoint::clock::now(), 0)},
                               app::DeviceInterruption{1, app::ResumeEpoch{0}}}
    })
                .has_value());
    REQUIRE(service.snapshot().state_ == app::PlaybackState::Paused);
    REQUIRE_FALSE(service.snapshot().pipelineRetained_);
    REQUIRE_FALSE(service.snapshot().session_.has_value());

    const auto resumed = service.handle(app::ResumeCommand{});

    REQUIRE(resumed.has_value());
    REQUIRE(resumed->state_ == app::PlaybackState::Resolving);
    REQUIRE(resumed->session_.has_value());
    REQUIRE(resumed->generation_ > context.generation_);
}

TEST_CASE("an early ordinary output start waits for buffering without a redelivery", "[application][playback]") {
    app::PlayerService      service;
    const app::PlaybackItem item{
        .queueItem_  = domain::QueueItemId{domain::Uuid::random_v4()},
        .track_      = domain::TrackId{domain::Uuid::random_v4()},
        .durationMs_ = 180000,
    };

    REQUIRE(service.handle(app::LoadCommand{.item_ = item, .playImmediately_ = true}).has_value());
    const auto context = service.event_context();

    const auto                 before = service.snapshot();
    const app::PlaybackStarted started{context, domain::SteadyTimePoint::clock::now(), 0};
    const auto                 early = service.handle(started);
    REQUIRE(early);
    CHECK(early->revision_ == before.revision_);
    CHECK(early->state_ == app::PlaybackState::Resolving);
    REQUIRE(service.handle(app::BufferingStarted{context})->state_ == app::PlaybackState::Playing);
    CHECK(service.handle(started)->revision_ == before.revision_ + 1);
}

TEST_CASE("player service does not reset generation when loading a replacement item", "[application][playback]") {
    app::PlayerService      service;
    const app::PlaybackItem first{
        .queueItem_  = domain::QueueItemId{domain::Uuid::random_v4()},
        .track_      = domain::TrackId{domain::Uuid::random_v4()},
        .durationMs_ = 180000,
    };
    const app::PlaybackItem second{
        .queueItem_  = domain::QueueItemId{domain::Uuid::random_v4()},
        .track_      = domain::TrackId{domain::Uuid::random_v4()},
        .durationMs_ = 240000,
    };

    REQUIRE(service.handle(app::LoadCommand{.item_ = first, .playImmediately_ = true}).has_value());
    const auto firstGeneration = service.snapshot().generation_;
    const auto result          = service.handle(app::LoadCommand{.item_ = second, .playImmediately_ = false});

    REQUIRE(result.has_value());
    REQUIRE(result->generation_ > firstGeneration);
    REQUIRE(result->state_ == app::PlaybackState::Stopped);
    REQUIRE_FALSE(result->session_.has_value());
}

TEST_CASE("player service changes intent during preparation without restarting the session",
          "[application][playback]") {
    app::PlayerService      service;
    const app::PlaybackItem item{
        .queueItem_  = domain::QueueItemId{domain::Uuid::random_v4()},
        .track_      = domain::TrackId{domain::Uuid::random_v4()},
        .durationMs_ = 180000,
    };

    REQUIRE(service.handle(app::LoadCommand{.item_ = item, .playImmediately_ = true}).has_value());
    const auto session = service.snapshot().session_;
    REQUIRE(service.handle(app::PauseCommand{})->intent_ == app::PlaybackIntent::Pause);
    const auto revision = service.snapshot().revision_;
    const auto resumed  = service.handle(app::ResumeCommand{});

    REQUIRE(resumed->state_ == app::PlaybackState::Resolving);
    REQUIRE(resumed->intent_ == app::PlaybackIntent::Play);
    REQUIRE(resumed->session_ == session);
    REQUIRE(resumed->generation_ == 1);
    REQUIRE(resumed->revision_ > revision);
}

TEST_CASE("player service reports play capability for active states", "[application][playback]") {
    app::PlayerService      service;
    const app::PlaybackItem item{
        .queueItem_  = domain::QueueItemId{domain::Uuid::random_v4()},
        .track_      = domain::TrackId{domain::Uuid::random_v4()},
        .durationMs_ = 180000,
    };

    REQUIRE(service.handle(app::LoadCommand{.item_ = item, .playImmediately_ = true})->canPlay_);
    const auto context = service.event_context();
    REQUIRE(service.handle(app::BufferingStarted{.context_ = context}).has_value());
    REQUIRE(service.handle(app::PlaybackStarted{context, domain::SteadyTimePoint::clock::now(), 0})->canPlay_);
    const app::PlaybackEnded end{context,
                                 app::DrainedOutput{clock_at(context, domain::SteadyTimePoint::clock::now(), 0, 0)}};
    REQUIRE(service.handle(end));
    REQUIRE(service.snapshot().state_ == app::PlaybackState::Stopped);
    REQUIRE(service.snapshot().canPlay_);
    REQUIRE_FALSE(service.snapshot().session_.has_value());
    REQUIRE(service.snapshot().positionMs_ == 0);
    REQUIRE(service.snapshot().generation_ == context.generation_ + 1);
    const auto stale = service.handle(end);
    REQUIRE(stale.has_value());
    REQUIRE(stale->state_ == app::PlaybackState::Stopped);
    REQUIRE(stale->generation_ == context.generation_ + 1);
}

TEST_CASE("player service retries a failed session with a new generation", "[application][playback]") {
    app::PlayerService      service;
    const app::PlaybackItem item{
        .queueItem_  = domain::QueueItemId{domain::Uuid::random_v4()},
        .track_      = domain::TrackId{domain::Uuid::random_v4()},
        .durationMs_ = 180000,
    };

    REQUIRE(service.handle(app::LoadCommand{.item_ = item, .playImmediately_ = true}).has_value());
    const auto session = service.snapshot().session_;
    REQUIRE(session.has_value());
    const auto                 context = service.event_context();
    const domain::ServiceError failure{
        .code_ = domain::ErrorCode::DecodeFailed, .messageKey_ = "player.decode_failed", .safeDetails_ = {}};
    REQUIRE(service.handle(app::PlaybackFailed{.context_ = context, .failure_ = {.error_ = failure}})->state_ ==
            app::PlaybackState::Failed);

    const auto retry = service.handle(app::PlayCommand{});

    REQUIRE(retry.has_value());
    REQUIRE(retry->state_ == app::PlaybackState::Resolving);
    REQUIRE(retry->session_ == session);
    REQUIRE(retry->generation_ == 2);
    REQUIRE_FALSE(retry->error_.has_value());
}

TEST_CASE("player service rejects seek while stopped", "[application][playback]") {
    app::PlayerService      service;
    const app::PlaybackItem item{
        .queueItem_  = domain::QueueItemId{domain::Uuid::random_v4()},
        .track_      = domain::TrackId{domain::Uuid::random_v4()},
        .durationMs_ = 180000,
        .source_     = app::PlaybackSource{domain::SourceId{domain::Uuid::random_v4()}, true},
    };

    REQUIRE(service.handle(app::LoadCommand{.item_ = item, .playImmediately_ = false}).has_value());
    const auto result = service.handle(app::SeekCommand{.positionMs_ = 1000});

    REQUIRE_FALSE(result.has_value());
    REQUIRE(result.error().error_.messageKey_ == "player.seek_unavailable");
    REQUIRE(service.snapshot().state_ == app::PlaybackState::Stopped);
}

TEST_CASE("player service clamps seek beyond a known duration to the track end", "[application][playback]") {
    app::PlayerService      service;
    const app::PlaybackItem item{
        .queueItem_  = domain::QueueItemId{domain::Uuid::random_v4()},
        .track_      = domain::TrackId{domain::Uuid::random_v4()},
        .durationMs_ = 180000,
        .source_     = app::PlaybackSource{domain::SourceId{domain::Uuid::random_v4()}, true},
    };

    REQUIRE(service.handle(app::LoadCommand{.item_ = item, .playImmediately_ = true}).has_value());
    const auto context = service.event_context();
    REQUIRE(service.handle(app::BufferingStarted{.context_ = context}).has_value());

    const auto result = service.handle(app::SeekCommand{.positionMs_ = 200000});

    REQUIRE(result.has_value());
    REQUIRE(result->positionMs_ == 180000);
    REQUIRE(result->state_ == app::PlaybackState::Seeking);
}

TEST_CASE("player service advances generation when seek invalidates a retained pipeline", "[application][playback]") {
    app::PlayerService      service;
    const app::PlaybackItem item{
        .queueItem_  = domain::QueueItemId{domain::Uuid::random_v4()},
        .track_      = domain::TrackId{domain::Uuid::random_v4()},
        .durationMs_ = 180000,
        .source_     = app::PlaybackSource{domain::SourceId{domain::Uuid::random_v4()}, true},
    };

    REQUIRE(service.handle(app::LoadCommand{.item_ = item, .playImmediately_ = true}).has_value());
    const auto context = service.event_context();
    REQUIRE(service.handle(app::BufferingStarted{.context_ = context}).has_value());
    REQUIRE(service.handle(app::PlaybackStarted{context, domain::SteadyTimePoint::clock::now(), 0}).has_value());

    const auto result = service.handle(app::SeekCommand{.positionMs_ = 1200});

    REQUIRE(result.has_value());
    REQUIRE(result->state_ == app::PlaybackState::Seeking);
    REQUIRE(result->session_ == context.session_);
    REQUIRE(result->generation_ == context.generation_ + 1);
    const auto stale = service.handle(app::PlaybackEnded{
        context, app::DrainedOutput{clock_at(context, domain::SteadyTimePoint::clock::now(), 0, 0)}});
    REQUIRE(stale.has_value());
    REQUIRE(stale->state_ == app::PlaybackState::Seeking);
    REQUIRE(stale->revision_ == result->revision_);
}

TEST_CASE("player service seeks a retained paused pipeline with a new generation", "[application][playback]") {
    app::PlayerService      service;
    const app::PlaybackItem item{
        .queueItem_  = domain::QueueItemId{domain::Uuid::random_v4()},
        .track_      = domain::TrackId{domain::Uuid::random_v4()},
        .durationMs_ = 180000,
        .source_     = app::PlaybackSource{domain::SourceId{domain::Uuid::random_v4()}, true},
    };

    REQUIRE(service.handle(app::LoadCommand{.item_ = item, .playImmediately_ = true}).has_value());
    const auto context = service.event_context();
    REQUIRE(service.handle(app::BufferingStarted{.context_ = context}).has_value());
    REQUIRE(service.handle(app::PlaybackStarted{context, domain::SteadyTimePoint::clock::now(), 0}).has_value());
    REQUIRE(service.handle(app::PauseCommand{})->state_ == app::PlaybackState::Paused);
    const auto result = service.handle(app::SeekCommand{.positionMs_ = 1200});

    REQUIRE(result.has_value());
    REQUIRE(result->state_ == app::PlaybackState::Seeking);
    REQUIRE(result->generation_ == context.generation_ + 1);
}

TEST_CASE("player service returns the current snapshot for invalid duration input", "[application][playback]") {
    app::PlayerService      service;
    const app::PlaybackItem item{
        .queueItem_  = domain::QueueItemId{domain::Uuid::random_v4()},
        .track_      = domain::TrackId{domain::Uuid::random_v4()},
        .durationMs_ = 0,
    };

    const auto result = service.handle(app::LoadCommand{.item_ = item, .playImmediately_ = false});

    REQUIRE_FALSE(result.has_value());
    REQUIRE(result.error().error_.code_ == domain::ErrorCode::InvalidArgument);
    const auto& rejected = result.error().snapshot_;
    const auto& current  = service.snapshot();
    REQUIRE(rejected.revision_ == current.revision_);
    REQUIRE(rejected.session_ == current.session_);
    REQUIRE(rejected.generation_ == current.generation_);
    REQUIRE(rejected.state_ == current.state_);
    REQUIRE(rejected.intent_ == current.intent_);
    REQUIRE(rejected.currentItem_ == current.currentItem_);
    REQUIRE(rejected.track_ == current.track_);
    REQUIRE(rejected.source_ == current.source_);
    REQUIRE(rejected.positionMs_ == current.positionMs_);
    REQUIRE(rejected.durationMs_ == current.durationMs_);
    REQUIRE(rejected.bufferedMs_ == current.bufferedMs_);
    REQUIRE(rejected.volume_ == current.volume_);
    REQUIRE(rejected.muted_ == current.muted_);
    REQUIRE(rejected.canPlay_ == current.canPlay_);
    REQUIRE(rejected.canSeek_ == current.canSeek_);
    REQUIRE(rejected.canGoNext_ == current.canGoNext_);
    REQUIRE(rejected.canGoPrevious_ == current.canGoPrevious_);
    REQUIRE(rejected.userInitiated_ == current.userInitiated_);
    REQUIRE_FALSE(rejected.error_.has_value());
    REQUIRE_FALSE(current.error_.has_value());
}

} /* namespace */
