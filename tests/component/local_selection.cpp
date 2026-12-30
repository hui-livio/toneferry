#include <catch2/catch_test_macros.hpp>

import std;
import ToneFerry.Core.Application;
import ToneFerry.Core.Audio;
import ToneFerry.Core.Domain;
import ToneFerry.Test.MockAudioOutput;
import ToneFerry.Test.MockByteStream;

namespace
{
namespace app    = tone_ferry::core::application;
namespace audio  = tone_ferry::core::audio;
namespace domain = tone_ferry::core::domain;
using domain::SteadyTimePoint;

constexpr audio::PcmFormat kFormat{
    .sampleRate_ = 48000, .layout_ = audio::ChannelLayout::Mono, .sampleType_ = audio::SampleType::Signed16};
constexpr std::array kFrame{std::byte{0x12}, std::byte{0x34}};

struct MemorySource final : app::ILocalTrackSource
{
    domain::LocalAssetId               asset_{domain::Uuid::random_v4()};
    domain::TrackId                    track_{domain::Uuid::random_v4()};
    std::optional<domain::OperationId> operation_{};
    std::thread::id                    thread_{};
    std::binary_semaphore*             lookupEntered_{};

    domain::Result<domain::TrackId> find_track(domain::LocalAssetId            requested,
                                               const domain::OperationContext& context) override
    {
        thread_    = std::this_thread::get_id();
        operation_ = context.operationId_;
        if (lookupEntered_)
        {
            lookupEntered_->release();
            const auto limit{SteadyTimePoint::clock::now() + std::chrono::seconds{1}};
            while (SteadyTimePoint::clock::now() < limit)
            {
                if (auto active{context.check_active(SteadyTimePoint::clock::now())}; !active)
                {
                    return std::unexpected(std::move(active.error()));
                }
                std::this_thread::sleep_for(std::chrono::milliseconds{1});
            }
            return std::unexpected(domain::ServiceError{
                .code_ = domain::ErrorCode::Internal, .messageKey_ = "test.lookup_not_cancelled", .safeDetails_ = {}});
        }
        if (requested != asset_)
        {
            return std::unexpected(domain::ServiceError{
                .code_ = domain::ErrorCode::NotFound, .messageKey_ = "test.asset", .safeDetails_ = {}});
        }
        return track_;
    }
};

struct Services final : app::ICompositionServices
{
    app::PlayerService&                      player_;
    std::thread::id                          database_{};
    std::thread::id                          savedOn_{};
    std::optional<app::PlaybackCheckpoint>   saved_{};
    std::move_only_function<void() noexcept> closeNotice_{};

    explicit Services(app::PlayerService& service) : player_{service}
    {
    }

    app::Status open_storage() override
    {
        database_ = std::this_thread::get_id();
        return {};
    }

    app::Status start_plugin_worker() override
    {
        return {};
    }

    void notify_closing() noexcept override
    {
        if (closeNotice_)
        {
            closeNotice_();
        }
    }

    app::Status quiesce_work(SteadyTimePoint) noexcept override
    {
        return {};
    }

    domain::Result<app::PlaybackCheckpoint> capture_playback_state(const domain::Result<audio::OutputTiming>&,
                                                                   SteadyTimePoint) override
    {
        return app::PlaybackCheckpoint::capture(player_);
    }

    app::Status save_playback_state(app::PlaybackCheckpoint value, SteadyTimePoint) override
    {
        savedOn_ = std::this_thread::get_id();
        saved_   = std::move(value);
        return {};
    }

    app::Status checkpoint_storage(SteadyTimePoint) override
    {
        return {};
    }

    void close_storage() noexcept override
    {
    }

    void release_platform() noexcept override
    {
    }
};

TEST_CASE("queued local selection delivers one result across the headless playback domains", "[headless][selection]")
{
    std::optional<domain::ErrorCode> expectedError{};
    bool                             closeDuringProbe{};
    bool                             loseOutputBeforeShutdown{};
    SECTION("successful audio probe")
    {
    }
    SECTION("successful audio probe followed by device loss")
    {
        loseOutputBeforeShutdown = true;
    }
    SECTION("unavailable audio adapter")
    {
        expectedError = domain::ErrorCode::AudioDeviceUnavailable;
    }
    SECTION("cancellation after audio preparation")
    {
        expectedError = domain::ErrorCode::Cancelled;
    }
    SECTION("shutdown during audio preparation")
    {
        closeDuringProbe = true;
        expectedError    = domain::ErrorCode::Cancelled;
    }

    std::binary_semaphore                  audioEntered{0};
    std::mutex                             audioGate;
    std::condition_variable_any            audioWake;
    MemorySource                           source;
    app::PlayerService                     player;
    std::optional<domain::OperationId>     probedOperation{};
    std::thread::id                        probedOn{};
    std::array<std::byte, kFrame.size()>   captured{};
    unsigned                               replies{};
    std::optional<app::PlayerCommandReply> reply{};
    std::optional<app::PlayerCommandReply> duringClose{};
    std::optional<app::Status>             stagedDuringClose{};
    std::thread::id                        deliveredOn{};
    auto                                   services{std::make_unique<Services>(player)};
    auto&                                  storage{*services};
    app::CompositionRoot  root{std::move(services),
                               std::make_unique<audio::test::MockAudioOutput>(1, std::vector<std::size_t>{})};
    app::PlaybackCommands commands{
        root, player, source,
        [&](audio::IAudioOutput& output, audio::PcmFormat negotiated, domain::LocalAssetId asset,
            const domain::OperationContext& context, std::stop_token stop) -> app::Status {
            probedOn        = std::this_thread::get_id();
            probedOperation = context.operationId_;
            if (expectedError == domain::ErrorCode::AudioDeviceUnavailable)
            {
                return std::unexpected(domain::ServiceError{.code_        = domain::ErrorCode::AudioDeviceUnavailable,
                                                            .messageKey_  = "test.device_lost",
                                                            .safeDetails_ = {}});
            }
            if (closeDuringProbe)
            {
                std::unique_lock lock{audioGate};
                audioEntered.release();
                audioWake.wait_for(lock, stop, std::chrono::seconds{3}, [] { return false; });
                if (!stop.stop_requested())
                {
                    return std::unexpected(domain::ServiceError{.code_        = domain::ErrorCode::Internal,
                                                                .messageKey_  = "test.audio_not_woken",
                                                                .safeDetails_ = {}});
                }
                /* Even a late successful Audio result must not commit the selection during shutdown. */
                return {};
            }
            audio::test::MockByteStream stream{
                {kFrame.begin(), kFrame.end()}
            };
            std::array<std::byte, kFrame.size()> buffer{};
            auto                                 read{stream.read(buffer)};
            if (!read || read->bytes_ != kFrame.size() || negotiated != kFormat || asset != source.asset_)
            {
                return std::unexpected(domain::ServiceError{
                    .code_ = domain::ErrorCode::InvalidState, .messageKey_ = "test.invalid_probe", .safeDetails_ = {}});
            }
            if (auto started{output.start()}; !started)
            {
                return started;
            }
            const auto written{output.submit_pcm({buffer, 1})};
            const auto bytes{static_cast<audio::test::MockAudioOutput&>(output).captured_bytes()};
            const bool wroteFrame{written.status_ == audio::WriteStatus::Ok && written.acceptedFrames_ == 1 &&
                                  bytes.size() == captured.size()};
            if (wroteFrame)
            {
                std::ranges::copy(bytes, captured.begin());
            }
            auto stopped{output.stop()};
            if (!wroteFrame)
            {
                return std::unexpected(domain::ServiceError{
                    .code_ = domain::ErrorCode::InvalidState, .messageKey_ = "test.invalid_probe", .safeDetails_ = {}});
            }
            if (stopped && expectedError == domain::ErrorCode::Cancelled)
            {
                context.cancellation_.cancel();
            }
            return stopped;
        }};
    REQUIRE(root.start(kFormat));
    const domain::OperationContext context{.operationId_  = domain::OperationId{domain::Uuid::random_v4()},
                                           .deadline_     = SteadyTimePoint::clock::now() + std::chrono::seconds{3},
                                           .cancellation_ = {},
                                           .retryBudget_  = {}};
    const domain::QueueItemId      before{domain::Uuid::random_v4()};
    const domain::TrackId          previousTrack{domain::Uuid::random_v4()};
    const app::LoadCommand         load{
        .item_ = {before, previousTrack, std::nullopt}
    };
    REQUIRE(commands.submit(load, context).result_);
    const app::SelectLocalItem select{source.asset_, domain::QueueItemId{domain::Uuid::random_v4()}};

    REQUIRE(commands.submit(select, context, [&](app::PlayerCommandReply result) noexcept {
        ++replies;
        deliveredOn = std::this_thread::get_id();
        reply       = std::move(result);
    }));
    REQUIRE_FALSE(reply);
    const auto whilePending{commands.submit(app::PlayCommand{}, context)};
    REQUIRE_FALSE(whilePending.result_);
    CHECK(whilePending.result_.error().error_.code_ == domain::ErrorCode::Busy);
    CHECK(whilePending.result_.error().snapshot_.currentItem_ == before);
    auto rejected{commands.submit(select, context, [&](app::PlayerCommandReply) noexcept { ++replies; })};
    REQUIRE_FALSE(rejected);
    CHECK(rejected.error().code_ == domain::ErrorCode::Busy);

    int delivered{};
    if (closeDuringProbe)
    {
        REQUIRE(root.deliver_one(true));
        REQUIRE(audioEntered.try_acquire_for(std::chrono::seconds{2}));
        REQUIRE_FALSE(reply);
        storage.closeNotice_ = [&] noexcept {
            auto fresh{context};
            fresh.cancellation_ = domain::CancellationToken{};
            duringClose         = commands.submit(app::PlayCommand{}, fresh);
            stagedDuringClose   = commands.submit(select, fresh, [&](app::PlayerCommandReply) noexcept { ++replies; });
        };
        REQUIRE(root.shutdown());
        REQUIRE(duringClose);
        REQUIRE_FALSE(duringClose->result_);
        CHECK(duringClose->result_.error().error_.code_ == domain::ErrorCode::InvalidState);
        CHECK(duringClose->result_.error().snapshot_.currentItem_ == before);
        REQUIRE(stagedDuringClose.has_value());
        REQUIRE_FALSE(stagedDuringClose->has_value());
        CHECK(stagedDuringClose->error().code_ == domain::ErrorCode::InvalidState);
    }
    else
    {
        for (; !reply && delivered < 4; ++delivered)
        {
            REQUIRE(root.deliver_one(true));
        }
        CHECK_FALSE(root.deliver_one());
        if (loseOutputBeforeShutdown)
        {
            bool deviceRemoved{};
            REQUIRE(root.post_audio(
                context,
                [](audio::IAudioOutput& output, audio::PcmFormat, const domain::OperationContext&,
                   std::stop_token) -> app::Status {
                    static_cast<audio::test::MockAudioOutput&>(output).set_devices({});
                    return {};
                },
                [&](domain::OperationId, app::Status result) noexcept { deviceRemoved = result.has_value(); }));
            REQUIRE(root.deliver_one(true));
            REQUIRE(deviceRemoved);
            const auto shutdown{root.shutdown()};
            REQUIRE_FALSE(shutdown);
            CHECK(shutdown.error().code_ == domain::ErrorCode::AudioDeviceUnavailable);
        }
        else
        {
            REQUIRE(root.shutdown());
        }
    }
    REQUIRE(reply);
    CHECK(replies == 1);
    CHECK_FALSE(context.cancellation_.is_cancelled());
    CHECK(deliveredOn == std::this_thread::get_id());
    CHECK(reply->operation_ == context.operationId_);
    CHECK(source.operation_ == context.operationId_);
    CHECK(probedOperation == context.operationId_);
    CHECK(source.thread_ != deliveredOn);
    CHECK(probedOn != deliveredOn);
    CHECK(probedOn != source.thread_);
    CHECK(storage.savedOn_ == storage.database_);
    CHECK(storage.savedOn_ != probedOn);
    REQUIRE(storage.saved_);
    if (expectedError)
    {
        REQUIRE_FALSE(reply->result_);
        if (!closeDuringProbe)
        {
            CHECK(delivered == 2);
        }
        CHECK(reply->result_.error().error_.code_ == *expectedError);
        if (*expectedError == domain::ErrorCode::AudioDeviceUnavailable)
        {
            CHECK(reply->result_.error().error_.messageKey_ == "test.device_lost");
        }
        CHECK(reply->result_.error().error_.operation_ == context.operationId_);
        CHECK(reply->result_.error().snapshot_.currentItem_ == before);
        CHECK(storage.saved_->item_ == before);
        CHECK(storage.saved_->track_ == previousTrack);
    }
    else
    {
        REQUIRE(reply->result_);
        CHECK(delivered == 3);
        CHECK(captured == kFrame);
        CHECK(reply->result_->currentItem_ == select.item_);
        CHECK(reply->result_->state_ == app::PlaybackState::Stopped);
        CHECK(storage.saved_->item_ == select.item_);
        CHECK(storage.saved_->track_ == source.track_);
    }
}

TEST_CASE("shutdown cancels an in-flight local lookup with an independent request token", "[headless][selection]")
{
    std::binary_semaphore                  lookupEntered{0};
    MemorySource                           source;
    app::PlayerService                     player;
    std::optional<app::PlayerCommandReply> reply{};
    unsigned                               replies{};
    source.lookupEntered_ = &lookupEntered;
    app::CompositionRoot  root{std::make_unique<Services>(player), audio::make_null_audio_output()};
    app::PlaybackCommands commands{
        root, player, source,
        [](audio::IAudioOutput&, audio::PcmFormat, domain::LocalAssetId, const domain::OperationContext&,
           std::stop_token) -> app::Status {
            return std::unexpected(domain::ServiceError{
                .code_ = domain::ErrorCode::Internal, .messageKey_ = "test.unexpected_prepare", .safeDetails_ = {}});
        }};
    REQUIRE(root.start(kFormat));
    const domain::OperationContext context{.operationId_  = domain::OperationId{domain::Uuid::random_v4()},
                                           .deadline_     = SteadyTimePoint::max(),
                                           .cancellation_ = {},
                                           .retryBudget_  = {}};
    const app::SelectLocalItem     selection{source.asset_, domain::QueueItemId{domain::Uuid::random_v4()}};
    REQUIRE(commands.submit(selection, context, [&](app::PlayerCommandReply result) noexcept {
        ++replies;
        reply = std::move(result);
    }));
    REQUIRE(lookupEntered.try_acquire_for(std::chrono::seconds{2}));
    REQUIRE(root.shutdown());
    REQUIRE(reply);
    CHECK(replies == 1);
    CHECK(reply->operation_ == context.operationId_);
    REQUIRE_FALSE(reply->result_);
    CHECK(reply->result_.error().error_.code_ == domain::ErrorCode::Cancelled);
    CHECK(reply->result_.error().snapshot_.state_ == app::PlaybackState::Idle);
    CHECK_FALSE(context.cancellation_.is_cancelled());
}

TEST_CASE("playback ports sharing a root serialize selections and check request activity first",
          "[headless][selection]")
{
    MemorySource                           source;
    app::PlayerService                     player;
    std::optional<app::PlayerCommandReply> reply{};
    unsigned                               rejectedReplies{};
    app::CompositionRoot                   root{std::make_unique<Services>(player), audio::make_null_audio_output()};
    const auto prepare{[](audio::IAudioOutput&, audio::PcmFormat, domain::LocalAssetId, const domain::OperationContext&,
                          std::stop_token) -> app::Status { return {}; }};
    app::PlaybackCommands first{root, player, source, prepare};
    app::PlaybackCommands second{root, player, source, prepare};
    REQUIRE(root.start(kFormat));

    const auto                 makeContext{[&] {
        return domain::OperationContext{.operationId_  = domain::OperationId{domain::Uuid::random_v4()},
                                        .deadline_     = SteadyTimePoint::max(),
                                        .cancellation_ = root.work_cancellation().child(),
                                        .retryBudget_  = {}};
    }};
    const auto                 firstContext{makeContext()};
    const auto                 secondContext{makeContext()};
    const app::SelectLocalItem original{source.asset_, domain::QueueItemId{domain::Uuid::random_v4()}};
    const app::SelectLocalItem replacement{source.asset_, domain::QueueItemId{domain::Uuid::random_v4()}};
    REQUIRE(first.submit(original, firstContext).result_);
    REQUIRE(first.submit(replacement, firstContext,
                         [&](app::PlayerCommandReply result) noexcept { reply = std::move(result); }));
    const auto rejectCompletion{[&](app::PlayerCommandReply) noexcept { ++rejectedReplies; }};

    auto inactive{makeContext()};
    inactive.deadline_ = SteadyTimePoint::min();
    for (const auto code : {domain::ErrorCode::DeadlineExceeded, domain::ErrorCode::Cancelled})
    {
        const auto sync{first.submit(app::PlayCommand{}, inactive)};
        REQUIRE_FALSE(sync.result_);
        CHECK(sync.result_.error().error_.code_ == code);
        CHECK(sync.result_.error().error_.operation_ == inactive.operationId_);
        CHECK(sync.result_.error().snapshot_.currentItem_ == original.item_);
        const auto async{second.submit(original, inactive, rejectCompletion)};
        REQUIRE_FALSE(async);
        CHECK(async.error().code_ == code);
        inactive.cancellation_.cancel();
    }
    const auto sync{second.submit(original, secondContext)};
    CHECK_FALSE(sync.result_);
    if (!sync.result_)
    {
        CHECK(sync.result_.error().error_.code_ == domain::ErrorCode::Busy);
        CHECK(sync.result_.error().error_.operation_ == secondContext.operationId_);
        CHECK(sync.result_.error().snapshot_.currentItem_ == original.item_);
    }
    const auto async{second.submit(original, secondContext, rejectCompletion)};
    REQUIRE_FALSE(async);
    CHECK(async.error().code_ == domain::ErrorCode::Busy);
    CHECK(async.error().operation_ == secondContext.operationId_);
    REQUIRE(root.deliver_one(true));
    REQUIRE(root.deliver_one(true));
    REQUIRE(root.deliver_one(true));
    REQUIRE(reply);
    REQUIRE(reply->result_);
    CHECK(reply->result_->currentItem_ == replacement.item_);
    CHECK(rejectedReplies == 0);
    const auto next{second.submit(original, secondContext)};
    REQUIRE(next.result_);
    CHECK(next.result_->currentItem_ == original.item_);
    REQUIRE(root.shutdown());
}

TEST_CASE("local selections scoped to stale playback cannot replace the current item", "[headless][selection]")
{
    MemorySource          source;
    app::PlayerService    player;
    unsigned              prepares{};
    unsigned              replies{};
    app::CompositionRoot  root{std::make_unique<Services>(player), audio::make_null_audio_output()};
    app::PlaybackCommands commands{root, player, source,
                                   [&](audio::IAudioOutput&, audio::PcmFormat, domain::LocalAssetId,
                                       const domain::OperationContext&, std::stop_token) -> app::Status {
                                       ++prepares;
                                       return {};
                                   }};
    REQUIRE(root.start(kFormat));
    const domain::OperationContext context{.operationId_  = domain::OperationId{domain::Uuid::random_v4()},
                                           .deadline_     = SteadyTimePoint::max(),
                                           .cancellation_ = {},
                                           .retryBudget_  = {}};
    const app::PlaybackItem        first{domain::QueueItemId{domain::Uuid::random_v4()}, source.track_, std::nullopt};
    const app::PlaybackItem        current{domain::QueueItemId{domain::Uuid::random_v4()}, source.track_, std::nullopt};
    const app::SelectLocalItem     selection{source.asset_, first.queueItem_};
    const auto firstLoad{commands.submit(app::LoadCommand{.item_ = first, .playImmediately_ = true}, context)};
    REQUIRE(firstLoad.result_);
    REQUIRE(firstLoad.result_->session_);
    const auto currentLoad{commands.submit(app::LoadCommand{.item_ = current, .playImmediately_ = true}, context)};
    REQUIRE(currentLoad.result_);
    REQUIRE(currentLoad.result_->session_);
    REQUIRE(firstLoad.result_->session_ != currentLoad.result_->session_);
    REQUIRE(firstLoad.result_->generation_ != currentLoad.result_->generation_);

    auto stale{context};
    stale.operationId_ = domain::OperationId{domain::Uuid::random_v4()};
    SECTION("stale session with the current generation")
    {
        stale.playbackSessionId_  = firstLoad.result_->session_;
        stale.playbackGeneration_ = currentLoad.result_->generation_;
    }
    SECTION("stale generation with the current session")
    {
        stale.playbackSessionId_  = currentLoad.result_->session_;
        stale.playbackGeneration_ = firstLoad.result_->generation_;
    }
    SECTION("stale generation without a session")
    {
        stale.playbackGeneration_ = firstLoad.result_->generation_;
    }

    const auto queued{commands.submit(selection, stale, [&](app::PlayerCommandReply) noexcept { ++replies; })};
    CHECK_FALSE(queued);
    if (!queued)
    {
        CHECK(queued.error().code_ == domain::ErrorCode::Conflict);
        CHECK(queued.error().operation_ == stale.operationId_);
    }
    while (root.deliver_one(true))
    {
    }
    CHECK(replies == 0);
    CHECK(prepares == 0);
    CHECK_FALSE(source.operation_);
    CHECK(player.snapshot().currentItem_ == current.queueItem_);

    const auto sync{commands.submit(selection, stale)};
    REQUIRE_FALSE(sync.result_);
    CHECK(sync.result_.error().error_.code_ == domain::ErrorCode::Conflict);
    CHECK(sync.result_.error().error_.operation_ == stale.operationId_);
    CHECK(sync.result_.error().snapshot_.revision_ == currentLoad.result_->revision_);
    CHECK(sync.result_.error().snapshot_.currentItem_ == current.queueItem_);
    CHECK_FALSE(source.operation_);
    REQUIRE(root.shutdown());
}

TEST_CASE("local selection cannot overwrite a newer revision from the Music lane", "[headless][selection]")
{
    MemorySource                           source;
    app::PlayerService                     player;
    std::optional<app::PlayerCommandReply> reply{};
    app::CompositionRoot                   root{std::make_unique<Services>(player), audio::make_null_audio_output()};
    app::PlaybackCommands commands{root, player, source,
                                   [](audio::IAudioOutput&, audio::PcmFormat, domain::LocalAssetId,
                                      const domain::OperationContext&, std::stop_token) -> app::Status { return {}; }};
    REQUIRE(root.start(kFormat));
    const domain::OperationContext context{.operationId_  = domain::OperationId{domain::Uuid::random_v4()},
                                           .deadline_     = SteadyTimePoint::max(),
                                           .cancellation_ = {},
                                           .retryBudget_  = {}};
    const app::PlaybackItem        item{domain::QueueItemId{domain::Uuid::random_v4()}, source.track_, std::nullopt};
    const auto loaded{commands.submit(app::LoadCommand{.item_ = item, .playImmediately_ = true}, context)};
    REQUIRE(loaded.result_);
    const auto                 eventContext{player.event_context()};
    const app::SelectLocalItem selection{source.asset_, domain::QueueItemId{domain::Uuid::random_v4()}};
    REQUIRE(commands.submit(selection, context,
                            [&](app::PlayerCommandReply result) noexcept { reply = std::move(result); }));
    REQUIRE(root.post(
        app::WorkerDomain::Music, context,
        [&](const domain::OperationContext&, std::stop_token) -> app::Status {
            auto updated{player.handle(app::BufferingStarted{eventContext})};
            if (!updated)
            {
                return std::unexpected(std::move(updated.error().error_));
            }
            return {};
        },
        [](domain::OperationId, app::Status) noexcept {}));
    while (root.deliver_one(true))
    {
    }
    REQUIRE(reply);
    REQUIRE_FALSE(reply->result_);
    CHECK(reply->result_.error().error_.code_ == domain::ErrorCode::Conflict);
    CHECK(reply->result_.error().error_.operation_ == context.operationId_);
    CHECK(reply->result_.error().snapshot_.state_ == app::PlaybackState::Buffering);
    CHECK(reply->result_.error().snapshot_.currentItem_ == item.queueItem_);
    CHECK(reply->result_.error().snapshot_.revision_ > loaded.result_->revision_);
    CHECK(reply->result_.error().snapshot_.session_ == loaded.result_->session_);
    CHECK(reply->result_.error().snapshot_.generation_ == loaded.result_->generation_);
    REQUIRE(root.shutdown());
}
} /* namespace */
