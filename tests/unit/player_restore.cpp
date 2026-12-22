#include <catch2/catch_test_macros.hpp>
#include <catch2/generators/catch_generators.hpp>

import std;
import ToneFerry.Core.Application;
import ToneFerry.Core.Audio;
import ToneFerry.Core.Domain;
import ToneFerry.Test.PlayerClockSample;
import ToneFerry.Test.VirtualClock;

namespace
{
namespace app    = tone_ferry::core::application;
namespace domain = tone_ferry::core::domain;
using namespace std::chrono_literals;

app::PlaybackSnapshot send(app::PlayerService& player, const auto& message)
{
    const auto result = player.handle(message);
    REQUIRE(result);
    return *result;
}

struct RestartFixture
{
    tone_ferry::test::VirtualClock time_;
    app::PlayerService             fresh_{[this] { return time_.now(); }};
    app::PlaybackItem item_{domain::QueueItemId{domain::Uuid::random_v4()}, domain::TrackId{domain::Uuid::random_v4()},
                            5000};
    app::PlaybackSource media_{
        domain::SourceId{domain::Uuid::random_v4()},
        true,
        {domain::VariantId{domain::Uuid::random_v4()}, domain::MediaExtent::FullTrack,
                         domain::MediaVersionId{domain::Uuid::random_v4()}}
    };

    app::PlaybackStarted start_at(const app::PlaybackEventContext& ctx, std::uint32_t ms,
                                  app::PlaybackStartEvidence evidence = {}) const
    {
        app::PlaybackStarted start{ctx, time_.now(), ms, media_, evidence};
        if (media_.edition_.previewEndMs_)
            start.previewWindow_ =
                tone_ferry::core::audio::PreviewFrameWindow::from_output(*media_.edition_.previewEndMs_, 1000, ms);
        return start;
    }

    app::SavedPlaybackPosition previous_checkpoint()
    {
        app::PlayerService previous{[this] { return time_.now(); }};
        send(previous, app::LoadCommand{item_, true});
        const auto ctx = previous.event_context();
        send(previous, app::BufferingStarted{ctx});
        send(previous, start_at(ctx, 0));
        time_.advance_by(8s);
        send(previous, app::PlaybackClockUpdated{ctx, tone_ferry::test::clock_at(ctx, time_.now(), 0, 8000)});
        const auto saved = previous.saved_position();
        REQUIRE(saved);
        REQUIRE(saved->positionMs_ == 8000);
        return *saved;
    }
};

TEST_CASE_METHOD(RestartFixture, "a second player must settle the authorized checkpoint, not a catalog hint",
                 "[application][restore]")
{
    const auto saved    = previous_checkpoint();
    const auto restored = send(fresh_, app::RestoreItemCommand{item_, saved});
    REQUIRE(restored.state_ == app::PlaybackState::Paused);
    CHECK_FALSE(restored.session_);
    CHECK_FALSE(restored.operation_);
    CHECK_FALSE(restored.activeBinding_);
    CHECK_FALSE(restored.canSeek_);
    CHECK_FALSE(restored.durationMs_);
    CHECK(restored.positionMs_ == 8000);
    REQUIRE(fresh_.saved_position());
    CHECK(fresh_.saved_position()->edition_ == media_.edition_);
    send(fresh_, app::ResumeCommand{});
    const auto ctx = fresh_.event_context();
    REQUIRE_FALSE(fresh_.restore_seek_target(ctx));
    REQUIRE_FALSE(fresh_.handle(app::PlaybackStarted{ctx, time_.now(), 8000, media_, app::SeekLanding{8000}}));
    const app::PlaybackEnded eof{
        ctx, app::DrainedSeekEnd{media_.id_, 8000, 8000, std::nullopt, media_.edition_}
    };
    REQUIRE_FALSE(fresh_.handle(eof));
    if (GENERATE(false, true))
        send(fresh_, app::BufferingStarted{ctx});
    const auto prepared = send(fresh_, app::SourceResolved{ctx, media_});
    REQUIRE_FALSE(prepared.activeBinding_);
    CHECK_FALSE(prepared.durationMs_);
    const auto target = fresh_.restore_seek_target(ctx);
    REQUIRE(target);
    auto expired      = ctx;
    expired.deadline_ = time_.now();
    CHECK_FALSE(fresh_.restore_seek_target(expired));
    REQUIRE(target->source_ == media_);
    REQUIRE(target->positionMs_ == 8000);
    const auto preparedAgain = send(fresh_, app::SourceResolved{ctx, media_});
    CHECK(preparedAgain.revision_ == prepared.revision_);
    REQUIRE(fresh_.restore_seek_target(ctx));
    CHECK(fresh_.restore_seek_target(ctx)->request_ == target->request_);
    REQUIRE_FALSE(fresh_.handle(eof)); /* Replaying the unissued EOF cannot satisfy the now-authorized target. */
    REQUIRE_FALSE(fresh_.handle(app::PlaybackStarted{ctx, time_.now(), 8000, media_, app::SeekLanding{8000}}));
    const app::PlaybackEnded issuedEnd{
        ctx, app::DrainedSeekEnd{target->source_.id_, target->positionMs_, target->positionMs_, std::nullopt,
                                 target->source_.edition_, target->request_}
    };
    send(fresh_, app::BufferingStarted{ctx});

    SECTION("only the actual seek landing can enter Playing")
    {
        auto landed = app::PlaybackStarted{
            ctx, time_.now(), target->positionMs_, target->source_,
            app::SeekLanding{target->positionMs_, target->request_}
        };
        bool valid = false;
        SECTION("first frame at the target")
        {
            valid = true;
        }
        SECTION("first decoded frame just after the target")
        {
            valid                    = true;
            landed.startPositionMs_ += 5;
        }
        SECTION("ordinary zero start")
        {
            landed.startPositionMs_ = 0;
            landed.evidence_        = {};
        }
        SECTION("correct number but ordinary start")
        {
            landed.evidence_ = {};
        }
        SECTION("seek to a different target")
        {
            landed.evidence_ = app::SeekLanding{5000, target->request_};
        }
        SECTION("first frame before the target")
        {
            --landed.startPositionMs_;
        }
        SECTION("right number on a different version")
        {
            landed.source_->edition_.version_ = domain::MediaVersionId{domain::Uuid::random_v4()};
        }
        const auto result = send(fresh_, landed);
        CHECK_FALSE(fresh_.restore_seek_target(ctx));
        if (valid)
        {
            CHECK(result.state_ == app::PlaybackState::Playing);
            CHECK(result.positionMs_ == landed.startPositionMs_);
            CHECK(result.activeBinding_ == media_);
            CHECK_FALSE(result.durationMs_);
        }
        else
        {
            CHECK(result.state_ == app::PlaybackState::Failed);
            CHECK_FALSE(result.activeBinding_);
            REQUIRE(fresh_.saved_position());
            CHECK(fresh_.saved_position()->positionMs_ == 8000);
            CHECK(ctx.cancellation_.is_cancelled());
        }
    }
    SECTION("the exact frameless EOF is a successful landing")
    {
        const bool pause = GENERATE(false, true);
        if (pause)
            send(fresh_, app::PauseCommand{});
        const auto result = send(fresh_, issuedEnd);
        CHECK(result.state_ == (pause ? app::PlaybackState::Paused : app::PlaybackState::Stopped));
        CHECK(result.atConfirmedEnd_ == pause);
        CHECK(result.activeBinding_ == media_);
        CHECK(result.durationMeasured_);
        CHECK(result.durationMs_ == 8000);
        CHECK_FALSE(result.session_);
        CHECK(send(fresh_, issuedEnd).revision_ == result.revision_);
    }
    SECTION("a superseding seek must keep its own target on reauthorization")
    {
        send(fresh_, app::SeekCommand{9000, item_.queueItem_});
        const auto next = fresh_.event_context();
        REQUIRE_FALSE(fresh_.restore_seek_target(next));
        send(fresh_, app::SourceResolved{next, media_});
        const auto moved = fresh_.restore_seek_target(next);
        REQUIRE(moved);
        CHECK(moved->positionMs_ == 9000);
        CHECK(moved->request_ != target->request_);
        REQUIRE_FALSE(fresh_.handle(start_at(next, 9000, app::SeekLanding{9000, target->request_})));
        REQUIRE(fresh_.saved_position());
        CHECK(fresh_.saved_position()->positionMs_ == 8000);
        send(fresh_, app::BufferingStarted{next});
        CHECK(send(fresh_, start_at(next, 9000, app::SeekLanding{9000, moved->request_})).positionMs_ == 9000);
    }
    SECTION("RAL-PLAY-03 bare EOF and truncation cannot consume the saved checkpoint")
    {
        /* en: No output has started for this restore. A clock alone cannot prove the seek landed.
           zh_CN: 此次恢复尚未起播，仅凭时钟不能证明定位已落地。 */
        const auto before{fresh_.snapshot()};
        const auto clock{tone_ferry::test::clock_at(ctx, time_.now(), saved.positionMs_, 0)};
        REQUIRE_FALSE(fresh_.handle(app::PlaybackEnded{ctx, app::DrainedOutput{clock}}));
        CHECK(fresh_.snapshot().revision_ == before.revision_);
        CHECK_FALSE(fresh_.snapshot().atConfirmedEnd_);
        REQUIRE(fresh_.saved_position());
        CHECK(fresh_.saved_position()->positionMs_ == saved.positionMs_);
        const app::PlaybackFailure truncated{
            .error_ = {.code_        = domain::ErrorCode::DecodeFailed,
                       .messageKey_  = "test.truncated",
                       .source_      = media_.id_,
                       .safeDetails_ = {}}
        };
        const auto failed{send(fresh_, app::PlaybackFailed{ctx, truncated})};
        REQUIRE(failed.state_ == app::PlaybackState::Failed);
        REQUIRE(failed.error_);
        CHECK(failed.error_->code_ == domain::ErrorCode::DecodeFailed);
        CHECK_FALSE(failed.atConfirmedEnd_);
        CHECK_FALSE(failed.durationMeasured_);
        CHECK(send(fresh_, issuedEnd).revision_ == failed.revision_);
        const auto retained{fresh_.saved_position()};
        REQUIRE(retained);
        CHECK(retained->item_ == saved.item_);
        CHECK(retained->track_ == saved.track_);
        CHECK(retained->source_ == saved.source_);
        CHECK(retained->edition_ == saved.edition_);
        CHECK(retained->positionMs_ == saved.positionMs_);
    }
    SECTION("a foreign timeline or wrong EOF cannot commit the restore")
    {
        auto proof = std::get<app::DrainedSeekEnd>(issuedEnd.drain_);
        if (GENERATE(false, true))
            proof.edition_.version_ = domain::MediaVersionId{domain::Uuid::random_v4()};
        else
            proof.endPositionMs_ = 5000;
        const auto result = send(fresh_, app::PlaybackEnded{ctx, proof});
        CHECK(result.state_ == app::PlaybackState::Failed);
        CHECK_FALSE(result.activeBinding_);
        CHECK_FALSE(result.atConfirmedEnd_);
        CHECK_FALSE(result.durationMeasured_);
        CHECK(result.positionMs_ == 8000);
    }
}

TEST_CASE_METHOD(RestartFixture, "restore resolution is per attempt even across failure or a released pause",
                 "[application][restore]")
{
    const auto saved = previous_checkpoint();
    send(fresh_, app::RestoreItemCommand{item_, saved});
    send(fresh_, app::PlayCommand{});
    const auto old = fresh_.event_context();
    SECTION("a different edition or a newly sequential stream cannot consume the checkpoint")
    {
        auto       changed    = media_;
        const bool sequential = GENERATE(false, true);
        if (sequential)
            changed.seekable_ = false;
        else
        {
            changed.edition_.extent_       = domain::MediaExtent::Preview;
            changed.edition_.previewEndMs_ = 30000;
        }
        const auto failed = send(fresh_, app::SourceResolved{old, changed});
        REQUIRE(failed.error_);
        CHECK(failed.error_->code_ == (sequential ? domain::ErrorCode::Unsupported : domain::ErrorCode::ResolveFailed));
        CHECK(failed.state_ == app::PlaybackState::Failed);
        CHECK_FALSE(fresh_.restore_seek_target(old));
    }
    SECTION("release before the first physical landing revokes the resolved seek")
    {
        send(fresh_, app::SourceResolved{old, media_});
        REQUIRE(fresh_.restore_seek_target(old));
        send(fresh_, app::OutputControlReady{old});
        auto pause = send(fresh_, app::PauseCommand{});
        send(fresh_, app::PlaybackPaused{old, pause.pendingPauseRequest_, {app::ReleasedOutput{}}});
        CHECK_FALSE(fresh_.restore_seek_target(old));
        CHECK_FALSE(fresh_.snapshot().canSeek_);
    }
    REQUIRE(fresh_.saved_position());
    CHECK(fresh_.saved_position()->positionMs_ == 8000);
    send(fresh_, app::PlayCommand{});
    const auto retry = fresh_.event_context();
    REQUIRE(retry.generation_ != old.generation_);
    send(fresh_, app::SourceResolved{old, media_});
    CHECK_FALSE(fresh_.restore_seek_target(retry));
    REQUIRE_FALSE(fresh_.handle(app::PlaybackEnded{
        retry, app::DrainedSeekEnd{media_.id_, 8000, 8000, std::nullopt, media_.edition_}
    }));
    send(fresh_, app::SourceResolved{retry, media_});
    CHECK_FALSE(fresh_.restore_seek_target(old));
    REQUIRE(fresh_.restore_seek_target(retry));
    CHECK(fresh_.restore_seek_target(retry)->positionMs_ == 8000);
    send(fresh_, app::StopCommand{});
    CHECK_FALSE(fresh_.saved_position());
    CHECK_FALSE(fresh_.restore_seek_target(retry));
    send(fresh_, app::PlayCommand{});
    const auto next = fresh_.event_context();
    send(fresh_, app::BufferingStarted{next});
    CHECK(send(fresh_, app::PlaybackStarted{next, time_.now(), 0, media_}).state_ == app::PlaybackState::Playing);
}

TEST_CASE_METHOD(RestartFixture, "RAL-DB-02 a zero landing cannot replace a saved checkpoint on retry",
                 "[application][restore]")
{
    const auto saved{previous_checkpoint()};
    send(fresh_, app::RestoreItemCommand{item_, saved});
    send(fresh_, app::ResumeCommand{});
    const auto old{fresh_.event_context()};
    send(fresh_, app::SourceResolved{old, media_});
    const auto first{fresh_.restore_seek_target(old)};
    REQUIRE(first);
    REQUIRE(first->positionMs_ == 8000);
    send(fresh_, app::BufferingStarted{old});
    const auto failed{send(fresh_, start_at(old, 0, app::SeekLanding{first->positionMs_, first->request_}))};
    REQUIRE(failed.state_ == app::PlaybackState::Failed);
    CHECK(old.cancellation_.is_cancelled());
    REQUIRE(fresh_.saved_position());
    CHECK(fresh_.saved_position()->positionMs_ == saved.positionMs_);
    CHECK(fresh_.saved_position()->edition_ == saved.edition_);

    send(fresh_, app::PlayCommand{});
    const auto retry{fresh_.event_context()};
    REQUIRE(retry.generation_ != old.generation_);
    send(fresh_, app::SourceResolved{retry, media_});
    const auto target{fresh_.restore_seek_target(retry)};
    REQUIRE(target);
    CHECK(target->positionMs_ == saved.positionMs_);
    CHECK(target->request_ != first->request_);
    send(fresh_, app::BufferingStarted{retry});
    /* en: A late success for the cancelled request cannot complete the new restore.
       zh_CN: 已取消请求的迟到成功回执不得完成新一轮恢复。 */
    const auto revision{fresh_.snapshot().revision_};
    CHECK(send(fresh_, start_at(old, 8000, app::SeekLanding{8000, first->request_})).revision_ == revision);
    const auto playing{send(fresh_, start_at(retry, 8000, app::SeekLanding{8000, target->request_}))};
    CHECK(playing.state_ == app::PlaybackState::Playing);
    CHECK(playing.positionMs_ == 8000);
    CHECK_FALSE(fresh_.restore_seek_target(retry));
}

TEST_CASE_METHOD(RestartFixture, "restoring a preview uses its clip window and physical teardown evidence",
                 "[application][restore]")
{
    media_.edition_.extent_       = domain::MediaExtent::Preview;
    media_.edition_.previewEndMs_ = 30000;
    const auto saved              = previous_checkpoint();
    const auto restored           = send(fresh_, app::RestoreItemCommand{item_, saved});
    CHECK(restored.durationMs_ == 30000);
    send(fresh_, app::PlayCommand{});
    const auto ctx = fresh_.event_context();
    send(fresh_, app::SourceResolved{ctx, media_});
    const auto target = fresh_.restore_seek_target(ctx);
    REQUIRE(target);
    const auto start = start_at(ctx, 8003, app::SeekLanding{target->positionMs_, target->request_});
    REQUIRE_FALSE(fresh_.handle(app::PlaybackStarted{ctx, time_.now(), 8003, media_, start.evidence_}));
    time_.advance_by(2ms);
    const auto closed = tone_ferry::test::checkpoint_at(start, time_.now(), 2);
    send(fresh_, app::OutputControlReady{ctx});
    const auto pause = send(fresh_, app::PauseCommand{});
    const auto released =
        send(fresh_, app::PlaybackPaused{ctx, pause.pendingPauseRequest_, {app::ReleasedOutput{closed}}});
    CHECK_FALSE(released.session_);
    CHECK(released.activeBinding_ == media_);
    REQUIRE(fresh_.saved_position());
    CHECK(fresh_.saved_position()->positionMs_ == 8005);
}

TEST_CASE_METHOD(RestartFixture, "restore only imports a checkpoint belonging to the current item at startup",
                 "[application][restore]")
{
    auto saved = previous_checkpoint();
    SECTION("another item")
    {
        saved.item_ = domain::QueueItemId{domain::Uuid::random_v4()};
    }
    SECTION("another track")
    {
        saved.track_ = domain::TrackId{domain::Uuid::random_v4()};
    }
    SECTION("no reproducible version")
    {
        saved.edition_.version_.reset();
    }
    SECTION("outside the bounded preview")
    {
        saved.edition_.extent_       = domain::MediaExtent::Preview;
        saved.edition_.previewEndMs_ = 7999;
    }
    const auto bad = fresh_.handle(app::RestoreItemCommand{item_, saved});
    REQUIRE_FALSE(bad);
    CHECK(bad.error().error_.code_ == domain::ErrorCode::InvalidArgument);
    CHECK(fresh_.snapshot().state_ == app::PlaybackState::Idle);
    const auto noOffset = send(fresh_, app::RestoreItemCommand{item_});
    CHECK(noOffset.state_ == app::PlaybackState::Paused);
    CHECK_FALSE(noOffset.session_);
    CHECK(noOffset.positionMs_ == 0);
    REQUIRE_FALSE(fresh_.handle(app::RestoreItemCommand{item_}));
    CHECK(fresh_.snapshot().revision_ == noOffset.revision_);
}
} /* namespace */
