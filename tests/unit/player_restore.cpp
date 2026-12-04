#include <catch2/catch_test_macros.hpp>
#include <catch2/generators/catch_generators.hpp>

import std;
import toneferry.core.application;
import toneferry.core.audio;
import toneferry.core.domain;
import toneferry.test.player_clock_sample;
import toneferry.test.virtual_clock;

namespace {
namespace app    = toneferry::core::application;
namespace domain = toneferry::core::domain;
using namespace std::chrono_literals;

app::PlaybackSnapshot send(app::PlayerService& player, const auto& message) {
    const auto result = player.handle(message);
    REQUIRE(result);
    return *result;
}

struct RestartFixture {
    toneferry::test::VirtualClock time;
    app::PlayerService            fresh{[this] { return time.now(); }};
    app::PlaybackItem   item{domain::QueueItemId{domain::Uuid::randomV4()}, domain::TrackId{domain::Uuid::randomV4()},
                             5000};
    app::PlaybackSource media{
        domain::SourceId{domain::Uuid::randomV4()},
        true,
        {domain::VariantId{domain::Uuid::randomV4()}, domain::MediaExtent::FullTrack,
                         domain::MediaVersionId{domain::Uuid::randomV4()}}
    };

    app::PlaybackStarted startAt(const app::PlaybackEventContext& ctx, std::uint32_t ms,
                                 app::PlaybackStartEvidence evidence = {}) const {
        app::PlaybackStarted start{ctx, time.now(), ms, media, evidence};
        if (media.edition.previewEndMs)
            start.previewWindow =
                toneferry::core::audio::PreviewFrameWindow::fromOutput(*media.edition.previewEndMs, 1000, ms);
        return start;
    }

    app::SavedPlaybackPosition previousCheckpoint() {
        app::PlayerService previous{[this] { return time.now(); }};
        send(previous, app::LoadCommand{item, true});
        const auto ctx = previous.eventContext();
        send(previous, app::BufferingStarted{ctx});
        send(previous, startAt(ctx, 0));
        time.advanceBy(8s);
        send(previous, app::PlaybackClockUpdated{ctx, toneferry::test::clockAt(ctx, time.now(), 0, 8000)});
        const auto saved = previous.savedPosition();
        REQUIRE(saved);
        REQUIRE(saved->positionMs == 8000);
        return *saved;
    }
};

TEST_CASE_METHOD(RestartFixture, "a second player must settle the authorized checkpoint, not a catalog hint",
                 "[application][restore]") {
    const auto saved    = previousCheckpoint();
    const auto restored = send(fresh, app::RestoreItemCommand{item, saved});
    REQUIRE(restored.state == app::PlaybackState::Paused);
    CHECK_FALSE(restored.session);
    CHECK_FALSE(restored.operation);
    CHECK_FALSE(restored.activeBinding);
    CHECK_FALSE(restored.canSeek);
    CHECK_FALSE(restored.durationMs);
    CHECK(restored.positionMs == 8000);
    REQUIRE(fresh.savedPosition());
    CHECK(fresh.savedPosition()->edition == media.edition);
    send(fresh, app::ResumeCommand{});
    const auto ctx = fresh.eventContext();
    REQUIRE_FALSE(fresh.restoreSeekTarget(ctx));
    REQUIRE_FALSE(fresh.handle(app::PlaybackStarted{ctx, time.now(), 8000, media, app::SeekLanding{8000}}));
    const app::PlaybackEnded eof{
        ctx, app::DrainedSeekEnd{media.id, 8000, 8000, std::nullopt, media.edition}
    };
    REQUIRE_FALSE(fresh.handle(eof));
    if (GENERATE(false, true))
        send(fresh, app::BufferingStarted{ctx});
    const auto prepared = send(fresh, app::SourceResolved{ctx, media});
    REQUIRE_FALSE(prepared.activeBinding);
    CHECK_FALSE(prepared.durationMs);
    const auto target = fresh.restoreSeekTarget(ctx);
    REQUIRE(target);
    auto expired     = ctx;
    expired.deadline = time.now();
    CHECK_FALSE(fresh.restoreSeekTarget(expired));
    REQUIRE(target->source == media);
    REQUIRE(target->positionMs == 8000);
    const auto preparedAgain = send(fresh, app::SourceResolved{ctx, media});
    CHECK(preparedAgain.revision == prepared.revision);
    REQUIRE(fresh.restoreSeekTarget(ctx));
    CHECK(fresh.restoreSeekTarget(ctx)->request == target->request);
    REQUIRE_FALSE(fresh.handle(eof)); /* Replaying the unissued EOF cannot satisfy the now-authorized target. */
    REQUIRE_FALSE(fresh.handle(app::PlaybackStarted{ctx, time.now(), 8000, media, app::SeekLanding{8000}}));
    const app::PlaybackEnded issuedEnd{
        ctx, app::DrainedSeekEnd{target->source.id, target->positionMs, target->positionMs, std::nullopt,
                                 target->source.edition, target->request}
    };
    send(fresh, app::BufferingStarted{ctx});

    SECTION("only the actual seek landing can enter Playing") {
        auto landed = app::PlaybackStarted{
            ctx, time.now(), target->positionMs, target->source, app::SeekLanding{target->positionMs, target->request}
        };
        bool valid = false;
        SECTION("first frame at the target") { valid = true; }
        SECTION("first decoded frame just after the target") {
            valid                   = true;
            landed.startPositionMs += 5;
        }
        SECTION("ordinary zero start") {
            landed.startPositionMs = 0;
            landed.evidence        = {};
        }
        SECTION("correct number but ordinary start") { landed.evidence = {}; }
        SECTION("seek to a different target") { landed.evidence = app::SeekLanding{5000, target->request}; }
        SECTION("first frame before the target") { --landed.startPositionMs; }
        SECTION("right number on a different version") {
            landed.source->edition.version = domain::MediaVersionId{domain::Uuid::randomV4()};
        }
        const auto result = send(fresh, landed);
        CHECK_FALSE(fresh.restoreSeekTarget(ctx));
        if (valid) {
            CHECK(result.state == app::PlaybackState::Playing);
            CHECK(result.positionMs == landed.startPositionMs);
            CHECK(result.activeBinding == media);
            CHECK_FALSE(result.durationMs);
        } else {
            CHECK(result.state == app::PlaybackState::Failed);
            CHECK_FALSE(result.activeBinding);
            REQUIRE(fresh.savedPosition());
            CHECK(fresh.savedPosition()->positionMs == 8000);
            CHECK(ctx.cancellation.isCancelled());
        }
    }
    SECTION("the exact frameless EOF is a successful landing") {
        const bool pause = GENERATE(false, true);
        if (pause)
            send(fresh, app::PauseCommand{});
        const auto result = send(fresh, issuedEnd);
        CHECK(result.state == (pause ? app::PlaybackState::Paused : app::PlaybackState::Stopped));
        CHECK(result.atConfirmedEnd == pause);
        CHECK(result.activeBinding == media);
        CHECK(result.durationMeasured);
        CHECK(result.durationMs == 8000);
        CHECK_FALSE(result.session);
        CHECK(send(fresh, issuedEnd).revision == result.revision);
    }
    SECTION("a superseding seek must keep its own target on reauthorization") {
        send(fresh, app::SeekCommand{9000, item.queueItem});
        const auto next = fresh.eventContext();
        REQUIRE_FALSE(fresh.restoreSeekTarget(next));
        send(fresh, app::SourceResolved{next, media});
        const auto moved = fresh.restoreSeekTarget(next);
        REQUIRE(moved);
        CHECK(moved->positionMs == 9000);
        CHECK(moved->request != target->request);
        REQUIRE_FALSE(fresh.handle(startAt(next, 9000, app::SeekLanding{9000, target->request})));
        REQUIRE(fresh.savedPosition());
        CHECK(fresh.savedPosition()->positionMs == 8000);
        send(fresh, app::BufferingStarted{next});
        CHECK(send(fresh, startAt(next, 9000, app::SeekLanding{9000, moved->request})).positionMs == 9000);
    }
    SECTION("a foreign timeline or wrong EOF cannot commit the restore") {
        auto proof = std::get<app::DrainedSeekEnd>(issuedEnd.drain);
        if (GENERATE(false, true))
            proof.edition.version = domain::MediaVersionId{domain::Uuid::randomV4()};
        else
            proof.endPositionMs = 5000;
        const auto result = send(fresh, app::PlaybackEnded{ctx, proof});
        CHECK(result.state == app::PlaybackState::Failed);
        CHECK_FALSE(result.activeBinding);
        CHECK_FALSE(result.atConfirmedEnd);
        CHECK_FALSE(result.durationMeasured);
        CHECK(result.positionMs == 8000);
    }
}

TEST_CASE_METHOD(RestartFixture, "restore resolution is per attempt even across failure or a released pause",
                 "[application][restore]") {
    const auto saved = previousCheckpoint();
    send(fresh, app::RestoreItemCommand{item, saved});
    send(fresh, app::PlayCommand{});
    const auto old = fresh.eventContext();
    SECTION("a different edition or a newly sequential stream cannot consume the checkpoint") {
        auto       changed    = media;
        const bool sequential = GENERATE(false, true);
        if (sequential)
            changed.seekable = false;
        else {
            changed.edition.extent       = domain::MediaExtent::Preview;
            changed.edition.previewEndMs = 30000;
        }
        const auto failed = send(fresh, app::SourceResolved{old, changed});
        REQUIRE(failed.error);
        CHECK(failed.error->code == (sequential ? domain::ErrorCode::Unsupported : domain::ErrorCode::ResolveFailed));
        CHECK(failed.state == app::PlaybackState::Failed);
        CHECK_FALSE(fresh.restoreSeekTarget(old));
    }
    SECTION("release before the first physical landing revokes the resolved seek") {
        send(fresh, app::SourceResolved{old, media});
        REQUIRE(fresh.restoreSeekTarget(old));
        send(fresh, app::OutputControlReady{old});
        auto pause = send(fresh, app::PauseCommand{});
        send(fresh, app::PlaybackPaused{old, pause.pendingPauseRequest, {app::ReleasedOutput{}}});
        CHECK_FALSE(fresh.restoreSeekTarget(old));
        CHECK_FALSE(fresh.snapshot().canSeek);
    }
    REQUIRE(fresh.savedPosition());
    CHECK(fresh.savedPosition()->positionMs == 8000);
    send(fresh, app::PlayCommand{});
    const auto retry = fresh.eventContext();
    REQUIRE(retry.generation != old.generation);
    send(fresh, app::SourceResolved{old, media});
    CHECK_FALSE(fresh.restoreSeekTarget(retry));
    REQUIRE_FALSE(fresh.handle(app::PlaybackEnded{
        retry, app::DrainedSeekEnd{media.id, 8000, 8000, std::nullopt, media.edition}
    }));
    send(fresh, app::SourceResolved{retry, media});
    CHECK_FALSE(fresh.restoreSeekTarget(old));
    REQUIRE(fresh.restoreSeekTarget(retry));
    CHECK(fresh.restoreSeekTarget(retry)->positionMs == 8000);
    send(fresh, app::StopCommand{});
    CHECK_FALSE(fresh.savedPosition());
    CHECK_FALSE(fresh.restoreSeekTarget(retry));
    send(fresh, app::PlayCommand{});
    const auto next = fresh.eventContext();
    send(fresh, app::BufferingStarted{next});
    CHECK(send(fresh, app::PlaybackStarted{next, time.now(), 0, media}).state == app::PlaybackState::Playing);
}

TEST_CASE_METHOD(RestartFixture, "restoring a preview uses its clip window and physical teardown evidence",
                 "[application][restore]") {
    media.edition.extent       = domain::MediaExtent::Preview;
    media.edition.previewEndMs = 30000;
    const auto saved           = previousCheckpoint();
    const auto restored        = send(fresh, app::RestoreItemCommand{item, saved});
    CHECK(restored.durationMs == 30000);
    send(fresh, app::PlayCommand{});
    const auto ctx = fresh.eventContext();
    send(fresh, app::SourceResolved{ctx, media});
    const auto target = fresh.restoreSeekTarget(ctx);
    REQUIRE(target);
    const auto start = startAt(ctx, 8003, app::SeekLanding{target->positionMs, target->request});
    REQUIRE_FALSE(fresh.handle(app::PlaybackStarted{ctx, time.now(), 8003, media, start.evidence}));
    time.advanceBy(2ms);
    const auto closed = toneferry::test::checkpointAt(start, time.now(), 2);
    send(fresh, app::OutputControlReady{ctx});
    const auto pause = send(fresh, app::PauseCommand{});
    const auto released =
        send(fresh, app::PlaybackPaused{ctx, pause.pendingPauseRequest, {app::ReleasedOutput{closed}}});
    CHECK_FALSE(released.session);
    CHECK(released.activeBinding == media);
    REQUIRE(fresh.savedPosition());
    CHECK(fresh.savedPosition()->positionMs == 8005);
}

TEST_CASE_METHOD(RestartFixture, "restore only imports a checkpoint belonging to the current item at startup",
                 "[application][restore]") {
    auto saved = previousCheckpoint();
    SECTION("another item") { saved.item = domain::QueueItemId{domain::Uuid::randomV4()}; }
    SECTION("another track") { saved.track = domain::TrackId{domain::Uuid::randomV4()}; }
    SECTION("no reproducible version") { saved.edition.version.reset(); }
    SECTION("outside the bounded preview") {
        saved.edition.extent       = domain::MediaExtent::Preview;
        saved.edition.previewEndMs = 7999;
    }
    const auto bad = fresh.handle(app::RestoreItemCommand{item, saved});
    REQUIRE_FALSE(bad);
    CHECK(bad.error().error.code == domain::ErrorCode::InvalidArgument);
    CHECK(fresh.snapshot().state == app::PlaybackState::Idle);
    const auto noOffset = send(fresh, app::RestoreItemCommand{item});
    CHECK(noOffset.state == app::PlaybackState::Paused);
    CHECK_FALSE(noOffset.session);
    CHECK(noOffset.positionMs == 0);
    REQUIRE_FALSE(fresh.handle(app::RestoreItemCommand{item}));
    CHECK(fresh.snapshot().revision == noOffset.revision);
}
} /* namespace */
