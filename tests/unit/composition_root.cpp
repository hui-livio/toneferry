#include <catch2/catch_test_macros.hpp>
#include <catch2/generators/catch_generators.hpp>
#include <catch2/matchers/catch_matchers.hpp>

import std;
import toneferry.core.application;
import toneferry.core.audio;
import toneferry.core.domain;
import toneferry.test.mock_audio_output;

namespace {

namespace app    = toneferry::core::application;
namespace audio  = toneferry::core::audio;
namespace domain = toneferry::core::domain;

constexpr audio::PcmFormat format{.sampleRate = 48000};

template <typename T>
concept CanCancel = requires(T token) { token.cancel(); };
static_assert(!CanCancel<decltype(std::declval<const app::CompositionRoot&>().workCancellation())>);

enum class Step {
    OpenStorage,
    StartPlugin,
    OpenAudio,
    StartAudio,
    NotifyClosing,
    Quiesce,
    Save,
    StopAudio,
    CloseAudio,
    Checkpoint,
    CloseStorage,
    ReleasePlatform,
};

struct Trace {
    void record(Step step) noexcept {
        if (count < steps.size()) {
            steps[count++] = step;
        } else {
            overflow = true;
        }
    }
    [[nodiscard]] std::span<const Step> view() const noexcept { return std::span{steps}.first(count); }

    std::array<Step, 24> steps{};
    std::size_t          count    = 0;
    bool                 overflow = false;
};

struct FixtureState {
    Trace                            trace;
    domain::SteadyTimePoint          quiesceDeadline{}, saveDeadline{}, checkpointDeadline{};
    app::CompositionRoot*            root            = nullptr;
    bool                             failPluginStart = false;
    std::optional<domain::ErrorCode> quiesceError;
    std::optional<domain::ErrorCode> saveError;
    bool                             failStop = false;
    std::optional<domain::ErrorCode> checkpointError;
    bool                             throwOnSave               = false;
    bool                             storageOpen               = false;
    bool                             admissionClosedAtNotice   = false;
    bool                             cancellationSeenAtQuiesce = false;
    bool                             snapshotAvailableAtSave   = false;
    bool                             commandRejectedDuringSave = false;
};

app::Status failure(domain::ErrorCode code, const char* messageKey) {
    return std::unexpected(domain::ServiceError{.code = code, .messageKey = messageKey, .safeDetails = {}});
}

class RecordingServices final : public app::ICompositionServices {
public:
    explicit RecordingServices(FixtureState& state) : state_(state) {}

    [[nodiscard]] app::Status openStorage() override {
        state_.trace.record(Step::OpenStorage);
        state_.storageOpen = true;
        return {};
    }
    [[nodiscard]] app::Status startPluginWorker() override {
        state_.trace.record(Step::StartPlugin);
        if (state_.failPluginStart) {
            return failure(domain::ErrorCode::PluginFailure, "test.plugin_start");
        }
        return {};
    }
    void notifyClosing() noexcept override {
        state_.trace.record(Step::NotifyClosing);
        state_.admissionClosedAtNotice = !state_.root->acceptsCommands();
    }
    app::Status quiesceWork(domain::SteadyTimePoint deadline) noexcept override {
        state_.quiesceDeadline = deadline;
        state_.trace.record(Step::Quiesce);
        state_.cancellationSeenAtQuiesce = state_.root->workCancellation().isCancelled();
        if (state_.quiesceError) {
            return failure(*state_.quiesceError, "test.quiesce");
        }
        return {};
    }
    [[nodiscard]] domain::Result<app::PlaybackCheckpoint> capturePlaybackState(const audio::IAudioOutput& output,
                                                                               domain::SteadyTimePoint) override {
        state_.snapshotAvailableAtSave   = state_.storageOpen && output.queryTiming().has_value();
        bool       called                = false;
        const auto result                = state_.root->dispatch([&] {
            called = true;
            return app::Status{};
        });
        state_.commandRejectedDuringSave = !called && !result && result.error().code == domain::ErrorCode::InvalidState;
        return app::PlaybackCheckpoint{};
    }
    [[nodiscard]] app::Status savePlaybackState(app::PlaybackCheckpoint, domain::SteadyTimePoint deadline) override {
        state_.saveDeadline = deadline;
        state_.trace.record(Step::Save);
        if (state_.throwOnSave) {
            throw std::runtime_error("test.save_exception");
        }
        if (state_.saveError) {
            return failure(*state_.saveError, "test.save");
        }
        return {};
    }
    [[nodiscard]] app::Status checkpointStorage(domain::SteadyTimePoint deadline) override {
        state_.checkpointDeadline = deadline;
        state_.trace.record(Step::Checkpoint);
        if (state_.checkpointError) {
            return failure(*state_.checkpointError, "test.checkpoint");
        }
        return {};
    }
    void closeStorage() noexcept override {
        state_.trace.record(Step::CloseStorage);
        state_.storageOpen = false;
    }
    void releasePlatform() noexcept override { state_.trace.record(Step::ReleasePlatform); }

private:
    FixtureState& state_;
};

class RecordingAudioOutput final : public audio::IAudioOutput {
public:
    explicit RecordingAudioOutput(FixtureState& state) : state_(state) {}

    [[nodiscard]] audio::DeviceList enumerateDevices() const override { return mock_.enumerateDevices(); }
    [[nodiscard]] audio::OptionalDevice defaultDevice() const override { return mock_.defaultDevice(); }
    [[nodiscard]] domain::Result<audio::PcmFormat> open(audio::DeviceSelection selection,
                                                        audio::PcmFormat       requested) override {
        state_.trace.record(Step::OpenAudio);
        return mock_.open(std::move(selection), requested);
    }
    [[nodiscard]] domain::Result<audio::OutputTiming> queryTiming() const override { return mock_.queryTiming(); }
    [[nodiscard]] audio::Status start() override {
        state_.trace.record(Step::StartAudio);
        return mock_.start();
    }
    [[nodiscard]] audio::WriteResult submitPcm(audio::PcmView pcm) noexcept override { return mock_.submitPcm(pcm); }
    [[nodiscard]] audio::Status pause() override { return mock_.pause(); }
    [[nodiscard]] audio::Status stop() override {
        state_.trace.record(Step::StopAudio);
        if (state_.failStop) {
            return failure(domain::ErrorCode::AudioDeviceUnavailable, "test.audio_stop");
        }
        return mock_.stop();
    }
    void close() noexcept override {
        state_.trace.record(Step::CloseAudio);
        mock_.close();
    }
    [[nodiscard]] audio::Status setVolume(float gain) override { return mock_.setVolume(gain); }

private:
    FixtureState&                state_;
    audio::test::MockAudioOutput mock_{1, {}};
};

struct Fixture {
    Fixture() { state.root = &root; }

    FixtureState         state;
    app::CompositionRoot root{std::make_unique<RecordingServices>(state),
                              std::make_unique<RecordingAudioOutput>(state)};
};

constexpr std::array normalOrder{
    Step::OpenStorage, Step::StartPlugin, Step::OpenAudio,  Step::NotifyClosing, Step::Quiesce,         Step::Save,
    Step::StopAudio,   Step::CloseAudio,  Step::Checkpoint, Step::CloseStorage,  Step::ReleasePlatform,
};

TEST_CASE("composition_root.admission_and_shutdown_order", "[core][lifecycle]") {
    Fixture fixture;
    auto&   root = fixture.root;
    REQUIRE_FALSE(root.acceptsCommands());
    REQUIRE_FALSE(root.dispatch([] { return app::Status{}; }).has_value());

    const auto background = root.workCancellation().child();
    REQUIRE(root.start(format).has_value());
    REQUIRE(root.acceptsCommands());
    REQUIRE_FALSE(background.isCancelled());
    REQUIRE_FALSE(root.start(format).has_value());

    bool recorded = false;
    REQUIRE(root.dispatch([&] {
                    recorded = true;
                    return app::Status{};
                })
                .has_value());
    REQUIRE(recorded);
    const auto reentrant = root.dispatch([&] { return root.shutdown(); });
    REQUIRE_FALSE(reentrant.has_value());
    REQUIRE(reentrant.error().code == domain::ErrorCode::Busy);

    REQUIRE(root.shutdown().has_value());
    REQUIRE(background.isCancelled());
    REQUIRE(fixture.state.admissionClosedAtNotice);
    REQUIRE(fixture.state.cancellationSeenAtQuiesce);
    REQUIRE(fixture.state.snapshotAvailableAtSave);
    REQUIRE(fixture.state.commandRejectedDuringSave);
    REQUIRE_FALSE(fixture.state.storageOpen);
    REQUIRE_FALSE(root.acceptsCommands());
    REQUIRE_FALSE(root.dispatch([] { return app::Status{}; }).has_value());
    REQUIRE(root.shutdown().has_value());
    REQUIRE_FALSE(fixture.state.trace.overflow);
    REQUIRE(std::ranges::equal(fixture.state.trace.view(), normalOrder));
}

TEST_CASE("composition_root.expired_deadline_still_joins_and_cleans_up", "[core][lifecycle]") {
    Fixture fixture;
    REQUIRE(fixture.root.start(format));
    const auto deadline = domain::SteadyTimePoint::min();
    const auto result   = fixture.root.shutdown(deadline);
    REQUIRE_FALSE(result);
    REQUIRE(result.error().code == domain::ErrorCode::DeadlineExceeded);
    REQUIRE(result.error().safeDetails.at("phase") == "quiesce");
    REQUIRE(fixture.state.quiesceDeadline == deadline);
    REQUIRE(fixture.state.saveDeadline == deadline);
    REQUIRE(fixture.state.checkpointDeadline == deadline);
    REQUIRE(fixture.state.cancellationSeenAtQuiesce);
    REQUIRE(std::ranges::equal(fixture.state.trace.view(), normalOrder));
    const auto repeated = fixture.root.shutdown();
    REQUIRE_FALSE(repeated);
    REQUIRE(repeated.error().code == domain::ErrorCode::DeadlineExceeded);
    REQUIRE(std::ranges::equal(fixture.state.trace.view(), normalOrder));
}

TEST_CASE("composition_root.shutdown_before_start_honors_deadline", "[core][lifecycle]") {
    Fixture    fixture;
    const auto deadline = GENERATE(domain::SteadyTimePoint::min(), domain::SteadyTimePoint::max());
    const auto result   = fixture.root.shutdown(deadline);
    const bool expired  = deadline == domain::SteadyTimePoint::min();
    REQUIRE(result.has_value() == !expired);
    if (expired) {
        REQUIRE(result.error().code == domain::ErrorCode::DeadlineExceeded);
        REQUIRE(result.error().safeDetails.at("phase") == "quiesce");
    }
    REQUIRE(fixture.root.workCancellation().isCancelled());
    REQUIRE_FALSE(fixture.root.acceptsCommands());
    constexpr std::array expected{Step::ReleasePlatform};
    REQUIRE(std::ranges::equal(fixture.state.trace.view(), expected));
    const auto repeated = fixture.root.shutdown();
    REQUIRE(repeated.has_value() == result.has_value());
    if (expired) {
        REQUIRE(repeated.error().code == domain::ErrorCode::DeadlineExceeded);
        REQUIRE(repeated.error().safeDetails == result.error().safeDetails);
    }
    REQUIRE(std::ranges::equal(fixture.state.trace.view(), expected));
}

TEST_CASE("composition_root.adapter_deadline_reports_phase", "[core][lifecycle]") {
    Fixture fixture;
    REQUIRE(fixture.root.start(format));
    const auto phase = GENERATE(std::string_view{"save"}, std::string_view{"checkpoint"});
    if (phase == "save") {
        fixture.state.saveError = domain::ErrorCode::DeadlineExceeded;
    } else {
        fixture.state.checkpointError = domain::ErrorCode::DeadlineExceeded;
    }
    const auto result = fixture.root.shutdown(domain::SteadyTimePoint::max());
    REQUIRE_FALSE(result);
    REQUIRE(result.error().code == domain::ErrorCode::DeadlineExceeded);
    REQUIRE(result.error().messageKey == (phase == "save" ? "test.save" : "test.checkpoint"));
    REQUIRE(result.error().safeDetails.contains("phase"));
    REQUIRE(result.error().safeDetails.at("phase") == phase);
    REQUIRE(std::ranges::equal(fixture.state.trace.view(), normalOrder));
    const auto repeated = fixture.root.shutdown();
    REQUIRE_FALSE(repeated);
    REQUIRE(repeated.error().safeDetails == result.error().safeDetails);
    REQUIRE(std::ranges::equal(fixture.state.trace.view(), normalOrder));
}

TEST_CASE("execution_domain.bounded_admission", "[core][execution]") {
    const domain::SteadyTimePoint now{};
    domain::OperationContext      context{.operationId  = domain::OperationId{domain::Uuid::timeV7()},
                                          .deadline     = now + std::chrono::seconds{1},
                                          .cancellation = {},
                                          .retryBudget  = {}};
    const auto                    policy =
        GENERATE(app::uiDomain, app::musicDomain, app::audioDomain, app::databaseDomain, app::pluginDomain);
    CAPTURE(policy.name);
    REQUIRE(policy.checkAdmission(context, now, policy.queueCapacity - 1, true));
    const auto full = policy.checkAdmission(context, now, policy.queueCapacity, true);
    REQUIRE_FALSE(full);
    REQUIRE(full.error().code == domain::ErrorCode::Busy);
    REQUIRE(full.error().operation == context.operationId);
    REQUIRE(full.error().safeDetails.at("domain") == policy.name);
    REQUIRE(full.error().safeDetails.at("queueDepth") == std::to_string(policy.queueCapacity));
    const auto closed = policy.checkAdmission(context, now, 0, false);
    REQUIRE_FALSE(closed);
    REQUIRE(closed.error().code == domain::ErrorCode::InvalidState);
    const auto expired = policy.checkAdmission(context, context.deadline, 0, true);
    REQUIRE_FALSE(expired);
    REQUIRE(expired.error().code == domain::ErrorCode::DeadlineExceeded);
    context.cancellation.cancel();
    const auto cancelled = policy.checkAdmission(context, now, 0, true);
    REQUIRE_FALSE(cancelled);
    REQUIRE(cancelled.error().code == domain::ErrorCode::Cancelled);
}

TEST_CASE("composition_root.cancellation_authority_is_scoped", "[core][lifecycle]") {
    Fixture fixture;
    REQUIRE(fixture.root.start(format).has_value());

    const auto observer  = fixture.root.workCancellation();
    const auto firstTask = observer.child();
    const auto sibling   = observer.child();
    firstTask.cancel();
    REQUIRE(firstTask.isCancelled());
    REQUIRE_FALSE(sibling.isCancelled());
    REQUIRE_FALSE(observer.isCancelled());
    REQUIRE(fixture.root.dispatch([] { return app::Status{}; }).has_value());

    REQUIRE(fixture.root.shutdown().has_value());
    REQUIRE(observer.isCancelled());
    REQUIRE(sibling.isCancelled());
    REQUIRE(observer.child().isCancelled());
}

TEST_CASE("composition_root.partial_startup_unwinds", "[core][lifecycle]") {
    Fixture fixture;
    SECTION("plugin startup fails before audio opens") {
        fixture.state.failPluginStart = true;
        const auto result             = fixture.root.start(format);
        REQUIRE_FALSE(result.has_value());
        REQUIRE(result.error().code == domain::ErrorCode::PluginFailure);
        constexpr std::array expected{Step::OpenStorage, Step::StartPlugin, Step::Quiesce, Step::CloseStorage,
                                      Step::ReleasePlatform};
        REQUIRE(std::ranges::equal(fixture.state.trace.view(), expected));
    }
    SECTION("failed audio open closes the attempted audio backend") {
        const auto result = fixture.root.start(audio::PcmFormat{});
        REQUIRE_FALSE(result.has_value());
        REQUIRE(result.error().code == domain::ErrorCode::InvalidArgument);
        constexpr std::array expected{Step::OpenStorage, Step::StartPlugin,  Step::OpenAudio,      Step::Quiesce,
                                      Step::CloseAudio,  Step::CloseStorage, Step::ReleasePlatform};
        REQUIRE(std::ranges::equal(fixture.state.trace.view(), expected));
    }
    REQUIRE_FALSE(fixture.root.acceptsCommands());
    REQUIRE(fixture.state.cancellationSeenAtQuiesce);
    REQUIRE(fixture.root.shutdown().has_value());
}

TEST_CASE("composition_root.shutdown_errors_preserve_cleanup", "[core][lifecycle]") {
    Fixture fixture;
    REQUIRE(fixture.root.start(format).has_value());
    fixture.state.saveError       = domain::ErrorCode::StorageFailure;
    fixture.state.failStop        = true;
    fixture.state.checkpointError = domain::ErrorCode::StorageFailure;
    const auto result             = fixture.root.shutdown();
    REQUIRE_FALSE(result.has_value());
    REQUIRE(result.error().code == domain::ErrorCode::StorageFailure);
    REQUIRE(result.error().messageKey == "test.save");
    const auto repeated = fixture.root.shutdown();
    REQUIRE_FALSE(repeated.has_value());
    REQUIRE(repeated.error().code == result.error().code);
    REQUIRE(repeated.error().messageKey == result.error().messageKey);
    REQUIRE(std::ranges::equal(fixture.state.trace.view(), normalOrder));
    REQUIRE_FALSE(fixture.state.storageOpen);
}

TEST_CASE("composition_root.unreconciled_transaction_skips_final_save", "[core][lifecycle]") {
    Fixture fixture;
    REQUIRE(fixture.root.start(format));
    fixture.state.quiesceError    = GENERATE(domain::ErrorCode::OutcomeUnknown, domain::ErrorCode::DeadlineExceeded);
    fixture.state.checkpointError = domain::ErrorCode::StorageFailure;
    const auto deadline           = domain::SteadyTimePoint::max();
    const auto result             = fixture.root.shutdown(deadline);
    REQUIRE_FALSE(result);
    REQUIRE(result.error().code == *fixture.state.quiesceError);
    REQUIRE(result.error().messageKey == "test.quiesce");
    REQUIRE(fixture.state.cancellationSeenAtQuiesce);
    REQUIRE(fixture.state.quiesceDeadline == deadline);
    REQUIRE(fixture.state.checkpointDeadline == deadline);
    constexpr std::array expected{Step::OpenStorage,  Step::StartPlugin,    Step::OpenAudio,  Step::NotifyClosing,
                                  Step::Quiesce,      Step::StopAudio,      Step::CloseAudio, Step::Checkpoint,
                                  Step::CloseStorage, Step::ReleasePlatform};
    REQUIRE(std::ranges::equal(fixture.state.trace.view(), expected));
    REQUIRE_FALSE(fixture.state.storageOpen);
    const auto repeated = fixture.root.shutdown();
    REQUIRE_FALSE(repeated);
    REQUIRE(repeated.error().code == result.error().code);
    REQUIRE(repeated.error().safeDetails == result.error().safeDetails);
    REQUIRE(std::ranges::equal(fixture.state.trace.view(), expected));
}

TEST_CASE("composition_root.shutdown_exception_releases_resources", "[core][lifecycle]") {
    Fixture fixture;
    REQUIRE(fixture.root.start(format).has_value());
    fixture.state.throwOnSave = true;
    REQUIRE_THROWS_AS(fixture.root.shutdown(), std::runtime_error);
    constexpr std::array expected{Step::OpenStorage,   Step::StartPlugin,  Step::OpenAudio,
                                  Step::NotifyClosing, Step::Quiesce,      Step::Save,
                                  Step::CloseAudio,    Step::CloseStorage, Step::ReleasePlatform};
    REQUIRE_FALSE(fixture.root.acceptsCommands());
    REQUIRE_THROWS_WITH(fixture.root.shutdown(), "test.save_exception");
    REQUIRE(std::ranges::equal(fixture.state.trace.view(), expected));
}

TEST_CASE("host logs one sanitized failure when shutdown throws", "[core][lifecycle][log]") {
    Fixture fixture;
    REQUIRE(fixture.root.start(format).has_value());
    fixture.state.throwOnSave = true;
    std::ostringstream diagnostics;
    REQUIRE_FALSE(app::runLoggedHostOperation(diagnostics, app::HostOperation::Shutdown,
                                              [&] { return fixture.root.shutdown(domain::SteadyTimePoint::max()); }));
    const auto record = diagnostics.str();
    CHECK(record.ends_with("}\n"));
    CHECK(std::ranges::count(record, '\n') == 1);
    CHECK(record.contains(R"("operation":"host.shutdown","resultCode":"Internal")"));
    CHECK_FALSE(record.contains("test.save_exception"));
}

class SourceStub final : public app::ILocalTrackSource {
public:
    using Lookup =
        std::function<domain::Result<domain::TrackId>(domain::LocalAssetId, const domain::OperationContext&)>;
    explicit SourceStub(Lookup lookup) : lookup_(std::move(lookup)) {}
    domain::Result<domain::TrackId> findTrack(domain::LocalAssetId            asset,
                                              const domain::OperationContext& context) override {
        return lookup_(asset, context);
    }

private:
    Lookup lookup_;
};

TEST_CASE("application command port correlates replies and preserves the last selected item", "[application][ports]") {
    Fixture                    fixture;
    app::PlayerService         player;
    const app::SelectLocalItem selection{domain::LocalAssetId{domain::Uuid::randomV4()},
                                         domain::QueueItemId{domain::Uuid::randomV4()}};
    const domain::TrackId      track{domain::Uuid::randomV4()};
    const auto                 makeContext = [&] {
        return domain::OperationContext{.operationId  = domain::OperationId{domain::Uuid::randomV4()},
                                        .deadline     = domain::SteadyTimePoint::max(),
                                        .cancellation = fixture.root.workCancellation().child(),
                                        .retryBudget  = {}};
    };
    auto                  request = makeContext();
    unsigned              lookups = 0;
    SourceStub            source{[&](domain::LocalAssetId asset, const domain::OperationContext& context) {
        ++lookups;
        CHECK(asset == selection.asset);
        CHECK(context.operationId == request.operationId);
        return track;
    }};
    app::PlaybackCommands commands{fixture.root, player, source};
    const auto            early = commands.submit(selection, request);
    REQUIRE_FALSE(early.result);
    CHECK(early.result.error().error.code == domain::ErrorCode::InvalidState);
    CHECK(early.result.error().error.operation == request.operationId);
    REQUIRE(fixture.root.start(format));

    SECTION("unstarted and expired work never calls the source") {
        request.deadline   = domain::SteadyTimePoint::min();
        const auto expired = commands.submit(selection, request);
        REQUIRE_FALSE(expired.result);
        CHECK(expired.result.error().error.code == domain::ErrorCode::DeadlineExceeded);
        request.cancellation.cancel();
        const auto cancelled = commands.submit(selection, request);
        REQUIRE_FALSE(cancelled.result);
        CHECK(cancelled.result.error().error.code == domain::ErrorCode::Cancelled);
        CHECK(lookups == 0);
    }

    SECTION("successful lookup and adapter failures use the same caller") {
        auto selected = commands.submit(selection, request);
        REQUIRE(selected.result);
        CHECK(selected.operation == request.operationId);
        CHECK(selected.result->currentItem == selection.item);
        CHECK(selected.result->track == track);
        CHECK(selected.result->state == app::PlaybackState::Stopped);
        CHECK_FALSE(selected.result->session);
        CHECK(lookups == 1);
        const auto                 revision = selected.result->revision;
        const auto                 second   = makeContext();
        const app::SelectLocalItem replacement{selection.asset, domain::QueueItemId{domain::Uuid::randomV4()}};
        const auto code = GENERATE(domain::ErrorCode::ProviderUnavailable, domain::ErrorCode::Cancelled);
        SourceStub substitute{
            [&](domain::LocalAssetId, const domain::OperationContext& ctx) -> domain::Result<domain::TrackId> {
                if (code == domain::ErrorCode::Cancelled) {
                    ctx.cancellation.cancel();
                    return track;
                }
                return std::unexpected(domain::ServiceError{
                    .code = code, .messageKey = "test.source_unavailable", .retryable = true, .safeDetails = {}});
            }};
        app::PlaybackCommands substituted{fixture.root, player, substitute};
        const auto            rejected = substituted.submit(replacement, second);
        REQUIRE_FALSE(rejected.result);
        CHECK(rejected.operation == second.operationId);
        CHECK(rejected.result.error().error.operation == second.operationId);
        CHECK(rejected.result.error().error.code == code);
        if (code == domain::ErrorCode::ProviderUnavailable) {
            CHECK(rejected.result.error().error.retryable);
            CHECK(rejected.result.error().error.messageKey == "test.source_unavailable");
        }
        CHECK(rejected.result.error().snapshot.revision == revision);
        CHECK(player.snapshot().currentItem == selection.item);
    }

    SECTION("player command failures retain the player snapshot") {
        const auto reply = commands.submit(app::PlayerCommand{app::PauseCommand{}}, request);
        REQUIRE_FALSE(reply.result);
        CHECK(reply.result.error().error.code == domain::ErrorCode::InvalidState);
        CHECK(reply.result.error().snapshot.state == app::PlaybackState::Idle);
        CHECK(lookups == 0);
    }
    REQUIRE(fixture.root.shutdown());
    const auto closed = commands.submit(selection, request);
    REQUIRE_FALSE(closed.result);
    CHECK(closed.result.error().error.code == domain::ErrorCode::Cancelled);
    const auto lookupsBefore = lookups;
    auto       fresh         = makeContext();
    fresh.cancellation       = domain::CancellationToken{};
    const auto afterShutdown = commands.submit(selection, fresh);
    REQUIRE_FALSE(afterShutdown.result);
    CHECK(afterShutdown.result.error().error.code == domain::ErrorCode::InvalidState);
    CHECK(lookups == lookupsBefore);
}

} /* namespace */
