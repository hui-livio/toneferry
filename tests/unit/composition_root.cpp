#include <catch2/catch_test_macros.hpp>
#include <catch2/generators/catch_generators.hpp>
#include <catch2/matchers/catch_matchers.hpp>

import std;
import ToneFerry.Core.Application;
import ToneFerry.Core.Audio;
import ToneFerry.Core.Domain;
import ToneFerry.Test.MockAudioOutput;

namespace
{

namespace app    = tone_ferry::core::application;
namespace audio  = tone_ferry::core::audio;
namespace domain = tone_ferry::core::domain;

constexpr audio::PcmFormat kFormat{.sampleRate_ = 48000};

template <typename T>
concept CanCancel = requires(T token) { token.cancel(); };
static_assert(!CanCancel<decltype(std::declval<const app::CompositionRoot&>().work_cancellation())>);

enum class Step
{
    OpenStorage,
    StartPlugin,
    OpenAudio,
    StartAudio,
    NotifyClosing,
    Quiesce,
    StopPlugin,
    Save,
    StopAudio,
    CloseAudio,
    Checkpoint,
    CloseStorage,
    ReleasePlatform,
};

struct Trace
{
    void record(Step step) noexcept
    {
        if (count_ < steps_.size())
        {
            steps_[count_++] = step;
        }
        else
        {
            overflow_ = true;
        }
    }

    [[nodiscard]] std::span<const Step> view() const noexcept
    {
        return std::span{steps_}.first(count_);
    }

    std::array<Step, 24> steps_{};
    std::size_t          count_    = 0;
    bool                 overflow_ = false;
};

struct FixtureState
{
    Trace                            trace_;
    std::thread::id                  openAudioOn_{}, queryAudioOn_{}, closeAudioOn_{}, stopAudioOn_{};
    domain::SteadyTimePoint          quiesceDeadline_{}, pluginDeadline_{}, saveDeadline_{}, checkpointDeadline_{};
    app::CompositionRoot*            root_            = nullptr;
    bool                             failPluginStart_ = false;
    std::optional<domain::ErrorCode> quiesceError_;
    bool                             failPluginStop_{};
    std::optional<domain::ErrorCode> saveError_;
    bool                             failTiming_{};
    std::optional<domain::ErrorCode> captureTimingError_;
    bool                             requireTiming_{};
    bool                             failStop_ = false;
    std::optional<domain::ErrorCode> checkpointError_;
    bool                             throwOnSave_               = false;
    bool                             storageOpen_               = false;
    bool                             admissionClosedAtNotice_   = false;
    bool                             cancellationSeenAtQuiesce_ = false;
    bool                             snapshotAvailableAtSave_   = false;
    bool                             commandRejectedDuringSave_ = false;
};

app::Status failure(domain::ErrorCode code, const char* messageKey)
{
    return std::unexpected(domain::ServiceError{.code_ = code, .messageKey_ = messageKey, .safeDetails_ = {}});
}

class RecordingServices final : public app::ICompositionServices
{
public:
    explicit RecordingServices(FixtureState& state) : state_(state)
    {
    }

    [[nodiscard]] app::Status open_storage() override
    {
        state_.trace_.record(Step::OpenStorage);
        state_.storageOpen_ = true;
        return {};
    }

    [[nodiscard]] app::Status start_plugin_worker() override
    {
        state_.trace_.record(Step::StartPlugin);
        if (state_.failPluginStart_)
        {
            return failure(domain::ErrorCode::PluginFailure, "test.plugin_start");
        }
        return {};
    }

    [[nodiscard]] app::Status stop_plugin_worker(domain::SteadyTimePoint deadline) override
    {
        state_.pluginDeadline_ = deadline;
        state_.trace_.record(Step::StopPlugin);
        if (state_.failPluginStop_)
        {
            return failure(domain::ErrorCode::PluginFailure, "test.plugin_stop");
        }
        return {};
    }

    void notify_closing() noexcept override
    {
        state_.trace_.record(Step::NotifyClosing);
        state_.admissionClosedAtNotice_ = !state_.root_->accepts_commands();
    }

    app::Status quiesce_work(domain::SteadyTimePoint deadline) noexcept override
    {
        state_.quiesceDeadline_ = deadline;
        state_.trace_.record(Step::Quiesce);
        state_.cancellationSeenAtQuiesce_ = state_.root_->work_cancellation().is_cancelled();
        if (state_.quiesceError_)
        {
            return failure(*state_.quiesceError_, "test.quiesce");
        }
        return {};
    }

    [[nodiscard]] domain::Result<app::PlaybackCheckpoint>
    capture_playback_state(const domain::Result<audio::OutputTiming>& timing, domain::SteadyTimePoint) override
    {
        if (!timing)
        {
            state_.captureTimingError_ = timing.error().code_;
            if (state_.requireTiming_)
            {
                return std::unexpected(timing.error());
            }
        }
        state_.snapshotAvailableAtSave_ = state_.storageOpen_;
        bool       called               = false;
        const auto result               = state_.root_->dispatch([&] {
            called = true;
            return app::Status{};
        });
        state_.commandRejectedDuringSave_ =
            !called && !result && result.error().code_ == domain::ErrorCode::InvalidState;
        return app::PlaybackCheckpoint{};
    }

    [[nodiscard]] app::Status save_playback_state(app::PlaybackCheckpoint, domain::SteadyTimePoint deadline) override
    {
        state_.saveDeadline_ = deadline;
        state_.trace_.record(Step::Save);
        if (state_.throwOnSave_)
        {
            throw std::runtime_error("test.save_exception");
        }
        if (state_.saveError_)
        {
            return failure(*state_.saveError_, "test.save");
        }
        return {};
    }

    [[nodiscard]] app::Status checkpoint_storage(domain::SteadyTimePoint deadline) override
    {
        state_.checkpointDeadline_ = deadline;
        state_.trace_.record(Step::Checkpoint);
        if (state_.checkpointError_)
        {
            return failure(*state_.checkpointError_, "test.checkpoint");
        }
        return {};
    }

    void close_storage() noexcept override
    {
        state_.trace_.record(Step::CloseStorage);
        state_.storageOpen_ = false;
    }

    void release_platform() noexcept override
    {
        state_.trace_.record(Step::ReleasePlatform);
    }

private:
    FixtureState& state_;
};

class RecordingAudioOutput final : public audio::IAudioOutput
{
public:
    explicit RecordingAudioOutput(FixtureState& state) : state_(state)
    {
    }

    [[nodiscard]] audio::DeviceList enumerate_devices() const override
    {
        return mock_.enumerate_devices();
    }

    [[nodiscard]] audio::OptionalDevice default_device() const override
    {
        return mock_.default_device();
    }

    [[nodiscard]] std::string opened_device_name() const override
    {
        return mock_.active_device_id().empty() ? std::string{} : "Opened test output";
    }

    [[nodiscard]] domain::Result<audio::PcmFormat> open(audio::DeviceSelection selection,
                                                        audio::PcmFormat       requested) override
    {
        state_.openAudioOn_ = std::this_thread::get_id();
        state_.trace_.record(Step::OpenAudio);
        return mock_.open(std::move(selection), requested);
    }

    [[nodiscard]] domain::Result<audio::OutputTiming> query_timing() const override
    {
        state_.queryAudioOn_ = std::this_thread::get_id();
        if (state_.failTiming_)
        {
            return std::unexpected(domain::ServiceError{.code_        = domain::ErrorCode::AudioDeviceUnavailable,
                                                        .messageKey_  = "test.audio_timing",
                                                        .safeDetails_ = {}});
        }
        return mock_.query_timing();
    }

    [[nodiscard]] audio::Status start() override
    {
        state_.trace_.record(Step::StartAudio);
        return mock_.start();
    }

    [[nodiscard]] audio::WriteResult submit_pcm(audio::PcmView pcm) noexcept override
    {
        return mock_.submit_pcm(pcm);
    }

    [[nodiscard]] audio::Status pause() override
    {
        return mock_.pause();
    }

    [[nodiscard]] audio::Status stop() override
    {
        state_.stopAudioOn_ = std::this_thread::get_id();
        state_.trace_.record(Step::StopAudio);
        if (state_.failStop_)
        {
            return failure(domain::ErrorCode::AudioDeviceUnavailable, "test.audio_stop");
        }
        return mock_.stop();
    }

    void close() noexcept override
    {
        state_.closeAudioOn_ = std::this_thread::get_id();
        state_.trace_.record(Step::CloseAudio);
        mock_.close();
    }

    [[nodiscard]] audio::Status set_volume(float gain) override
    {
        return mock_.set_volume(gain);
    }

private:
    FixtureState&                state_;
    audio::test::MockAudioOutput mock_{1, {}};
};

struct Fixture
{
    Fixture()
    {
        state_.root_ = &root_;
    }

    FixtureState         state_;
    app::CompositionRoot root_{std::make_unique<RecordingServices>(state_),
                               std::make_unique<RecordingAudioOutput>(state_)};
};

constexpr std::array kNormalOrder{
    Step::OpenStorage, Step::StartPlugin, Step::OpenAudio,    Step::NotifyClosing,
    Step::Quiesce,     Step::StopPlugin,  Step::Save,         Step::StopAudio,
    Step::CloseAudio,  Step::Checkpoint,  Step::CloseStorage, Step::ReleasePlatform,
};

TEST_CASE("composition_root publishes the opened output without querying the current default", "[core][lifecycle]")
{
    Fixture fixture;
    CHECK(fixture.root_.opened_audio_output() == nullptr);
    REQUIRE(fixture.root_.start(kFormat));
    const auto* output{fixture.root_.opened_audio_output()};
    REQUIRE(output);
    CHECK(output->deviceName_ == "Opened test output");
    CHECK(output->format_ == kFormat);
    REQUIRE(fixture.root_.shutdown());
    CHECK(fixture.root_.opened_audio_output() == nullptr);
}

TEST_CASE("composition_root.admission_and_shutdown_order", "[core][lifecycle]")
{
    Fixture fixture;
    auto&   root = fixture.root_;
    REQUIRE_FALSE(root.accepts_commands());
    REQUIRE_FALSE(root.dispatch([] { return app::Status{}; }).has_value());

    const auto background = root.work_cancellation().child();
    REQUIRE(root.start(kFormat).has_value());
    REQUIRE(root.accepts_commands());
    REQUIRE_FALSE(background.is_cancelled());
    REQUIRE_FALSE(root.start(kFormat).has_value());

    bool recorded = false;
    REQUIRE(root.dispatch([&] {
                    recorded = true;
                    return app::Status{};
                })
                .has_value());
    REQUIRE(recorded);
    const auto reentrant = root.dispatch([&] { return root.shutdown(); });
    REQUIRE_FALSE(reentrant.has_value());
    REQUIRE(reentrant.error().code_ == domain::ErrorCode::Busy);

    REQUIRE(root.shutdown().has_value());
    REQUIRE(background.is_cancelled());
    REQUIRE(fixture.state_.admissionClosedAtNotice_);
    REQUIRE(fixture.state_.cancellationSeenAtQuiesce_);
    REQUIRE(fixture.state_.snapshotAvailableAtSave_);
    CHECK(fixture.state_.openAudioOn_ != std::thread::id{});
    CHECK(fixture.state_.openAudioOn_ != std::this_thread::get_id());
    CHECK(fixture.state_.queryAudioOn_ == fixture.state_.openAudioOn_);
    CHECK(fixture.state_.stopAudioOn_ == fixture.state_.openAudioOn_);
    CHECK(fixture.state_.closeAudioOn_ == fixture.state_.openAudioOn_);
    REQUIRE(fixture.state_.commandRejectedDuringSave_);
    REQUIRE_FALSE(fixture.state_.storageOpen_);
    REQUIRE_FALSE(root.accepts_commands());
    REQUIRE_FALSE(root.dispatch([] { return app::Status{}; }).has_value());
    REQUIRE(root.shutdown().has_value());
    REQUIRE_FALSE(fixture.state_.trace_.overflow_);
    REQUIRE(std::ranges::equal(fixture.state_.trace_.view(), kNormalOrder));
}

TEST_CASE("composition_root.expired_deadline_still_joins_and_cleans_up", "[core][lifecycle]")
{
    Fixture fixture;
    REQUIRE(fixture.root_.start(kFormat));
    const auto deadline = domain::SteadyTimePoint::min();
    const auto result   = fixture.root_.shutdown(deadline);
    REQUIRE_FALSE(result);
    REQUIRE(result.error().code_ == domain::ErrorCode::DeadlineExceeded);
    REQUIRE(result.error().safeDetails_.at("phase") == "quiesce");
    REQUIRE(fixture.state_.quiesceDeadline_ == deadline);
    REQUIRE(fixture.state_.pluginDeadline_ == deadline);
    REQUIRE(fixture.state_.saveDeadline_ == deadline);
    REQUIRE(fixture.state_.checkpointDeadline_ == deadline);
    REQUIRE(fixture.state_.cancellationSeenAtQuiesce_);
    REQUIRE(std::ranges::equal(fixture.state_.trace_.view(), kNormalOrder));
    const auto repeated = fixture.root_.shutdown();
    REQUIRE_FALSE(repeated);
    REQUIRE(repeated.error().code_ == domain::ErrorCode::DeadlineExceeded);
    REQUIRE(std::ranges::equal(fixture.state_.trace_.view(), kNormalOrder));
}

TEST_CASE("composition_root.shutdown_before_start_honors_deadline", "[core][lifecycle]")
{
    Fixture    fixture;
    const auto deadline = GENERATE(domain::SteadyTimePoint::min(), domain::SteadyTimePoint::max());
    const auto result   = fixture.root_.shutdown(deadline);
    const bool expired  = deadline == domain::SteadyTimePoint::min();
    REQUIRE(result.has_value() == !expired);
    if (expired)
    {
        REQUIRE(result.error().code_ == domain::ErrorCode::DeadlineExceeded);
        REQUIRE(result.error().safeDetails_.at("phase") == "quiesce");
    }
    REQUIRE(fixture.root_.work_cancellation().is_cancelled());
    REQUIRE_FALSE(fixture.root_.accepts_commands());
    constexpr std::array kExpected{Step::ReleasePlatform};
    REQUIRE(std::ranges::equal(fixture.state_.trace_.view(), kExpected));
    const auto repeated = fixture.root_.shutdown();
    REQUIRE(repeated.has_value() == result.has_value());
    if (expired)
    {
        REQUIRE(repeated.error().code_ == domain::ErrorCode::DeadlineExceeded);
        REQUIRE(repeated.error().safeDetails_ == result.error().safeDetails_);
    }
    REQUIRE(std::ranges::equal(fixture.state_.trace_.view(), kExpected));
}

TEST_CASE("composition_root.adapter_deadline_reports_phase", "[core][lifecycle]")
{
    Fixture fixture;
    REQUIRE(fixture.root_.start(kFormat));
    const auto phase = GENERATE(std::string_view{"save"}, std::string_view{"checkpoint"});
    if (phase == "save")
    {
        fixture.state_.saveError_ = domain::ErrorCode::DeadlineExceeded;
    }
    else
    {
        fixture.state_.checkpointError_ = domain::ErrorCode::DeadlineExceeded;
    }
    const auto result = fixture.root_.shutdown(domain::SteadyTimePoint::max());
    REQUIRE_FALSE(result);
    REQUIRE(result.error().code_ == domain::ErrorCode::DeadlineExceeded);
    REQUIRE(result.error().messageKey_ == (phase == "save" ? "test.save" : "test.checkpoint"));
    REQUIRE(result.error().safeDetails_.contains("phase"));
    REQUIRE(result.error().safeDetails_.at("phase") == phase);
    REQUIRE(std::ranges::equal(fixture.state_.trace_.view(), kNormalOrder));
    const auto repeated = fixture.root_.shutdown();
    REQUIRE_FALSE(repeated);
    REQUIRE(repeated.error().safeDetails_ == result.error().safeDetails_);
    REQUIRE(std::ranges::equal(fixture.state_.trace_.view(), kNormalOrder));
}

TEST_CASE("execution_domain.bounded_admission", "[core][execution]")
{
    const domain::SteadyTimePoint now{};
    domain::OperationContext      context{.operationId_  = domain::OperationId{domain::Uuid::time_v7()},
                                          .deadline_     = now + std::chrono::seconds{1},
                                          .cancellation_ = {},
                                          .retryBudget_  = {}};
    const auto                    policy =
        GENERATE(app::kUiDomain, app::kMusicDomain, app::kAudioDomain, app::kDatabaseDomain, app::kPluginDomain);
    CAPTURE(policy.name_);
    REQUIRE(policy.check_admission(context, now, policy.queueCapacity_ - 1, true));
    const auto full = policy.check_admission(context, now, policy.queueCapacity_, true);
    REQUIRE_FALSE(full);
    REQUIRE(full.error().code_ == domain::ErrorCode::Busy);
    REQUIRE(full.error().operation_ == context.operationId_);
    REQUIRE(full.error().safeDetails_.at("domain") == policy.name_);
    REQUIRE(full.error().safeDetails_.at("queueDepth") == std::to_string(policy.queueCapacity_));
    const auto closed = policy.check_admission(context, now, 0, false);
    REQUIRE_FALSE(closed);
    REQUIRE(closed.error().code_ == domain::ErrorCode::InvalidState);
    const auto expired = policy.check_admission(context, context.deadline_, 0, true);
    REQUIRE_FALSE(expired);
    REQUIRE(expired.error().code_ == domain::ErrorCode::DeadlineExceeded);
    context.cancellation_.cancel();
    const auto cancelled = policy.check_admission(context, now, 0, true);
    REQUIRE_FALSE(cancelled);
    REQUIRE(cancelled.error().code_ == domain::ErrorCode::Cancelled);
}

TEST_CASE("composition_root.cancellation_authority_is_scoped", "[core][lifecycle]")
{
    Fixture fixture;
    REQUIRE(fixture.root_.start(kFormat).has_value());

    const auto observer  = fixture.root_.work_cancellation();
    const auto firstTask = observer.child();
    const auto sibling   = observer.child();
    firstTask.cancel();
    REQUIRE(firstTask.is_cancelled());
    REQUIRE_FALSE(sibling.is_cancelled());
    REQUIRE_FALSE(observer.is_cancelled());
    REQUIRE(fixture.root_.dispatch([] { return app::Status{}; }).has_value());

    REQUIRE(fixture.root_.shutdown().has_value());
    REQUIRE(observer.is_cancelled());
    REQUIRE(sibling.is_cancelled());
    REQUIRE(observer.child().is_cancelled());
}

TEST_CASE("composition_root.partial_startup_unwinds", "[core][lifecycle]")
{
    Fixture fixture;
    SECTION("plugin startup fails before audio opens")
    {
        fixture.state_.failPluginStart_ = true;
        const auto result               = fixture.root_.start(kFormat);
        REQUIRE_FALSE(result.has_value());
        REQUIRE(result.error().code_ == domain::ErrorCode::PluginFailure);
        constexpr std::array kExpected{Step::OpenStorage, Step::StartPlugin,  Step::Quiesce,
                                       Step::StopPlugin,  Step::CloseStorage, Step::ReleasePlatform};
        REQUIRE(std::ranges::equal(fixture.state_.trace_.view(), kExpected));
    }
    SECTION("a missing fixed route never opens the available default device")
    {
        const auto result{fixture.root_.start(kFormat, {audio::DeviceRouteMode::Fixed, "missing"})};
        REQUIRE_FALSE(result);
        CHECK(result.error().code_ == domain::ErrorCode::AudioDeviceUnavailable);
        CHECK(fixture.state_.openAudioOn_ != std::this_thread::get_id());
        CHECK(fixture.state_.closeAudioOn_ == fixture.state_.openAudioOn_);
        CHECK(std::ranges::count(fixture.state_.trace_.view(), Step::OpenAudio) == 1);
    }
    SECTION("failed audio open closes the attempted audio backend")
    {
        const auto result = fixture.root_.start(audio::PcmFormat{});
        REQUIRE_FALSE(result.has_value());
        REQUIRE(result.error().code_ == domain::ErrorCode::InvalidArgument);
        constexpr std::array kExpected{Step::OpenStorage, Step::StartPlugin, Step::OpenAudio,    Step::Quiesce,
                                       Step::StopPlugin,  Step::CloseAudio,  Step::CloseStorage, Step::ReleasePlatform};
        REQUIRE(std::ranges::equal(fixture.state_.trace_.view(), kExpected));
    }
    REQUIRE_FALSE(fixture.root_.accepts_commands());
    REQUIRE(fixture.state_.cancellationSeenAtQuiesce_);
    REQUIRE(fixture.root_.shutdown().has_value());
}

TEST_CASE("composition_root.shutdown_errors_preserve_cleanup", "[core][lifecycle]")
{
    Fixture fixture;
    REQUIRE(fixture.root_.start(kFormat).has_value());
    fixture.state_.failPluginStop_  = GENERATE(false, true);
    fixture.state_.saveError_       = domain::ErrorCode::StorageFailure;
    fixture.state_.failStop_        = true;
    fixture.state_.checkpointError_ = domain::ErrorCode::StorageFailure;
    const auto result               = fixture.root_.shutdown();
    REQUIRE_FALSE(result.has_value());
    CHECK(result.error().code_ ==
          (fixture.state_.failPluginStop_ ? domain::ErrorCode::PluginFailure : domain::ErrorCode::StorageFailure));
    CHECK(result.error().messageKey_ == (fixture.state_.failPluginStop_ ? "test.plugin_stop" : "test.save"));
    const auto repeated = fixture.root_.shutdown();
    REQUIRE_FALSE(repeated.has_value());
    REQUIRE(repeated.error().code_ == result.error().code_);
    REQUIRE(repeated.error().messageKey_ == result.error().messageKey_);
    REQUIRE(std::ranges::equal(fixture.state_.trace_.view(), kNormalOrder));
    REQUIRE_FALSE(fixture.state_.storageOpen_);
}

TEST_CASE("composition_root.saves_a_confirmed_checkpoint_when_audio_timing_is_unavailable", "[core][lifecycle]")
{
    Fixture fixture;
    REQUIRE(fixture.root_.start(kFormat));
    fixture.state_.failTiming_      = true;
    fixture.state_.checkpointError_ = domain::ErrorCode::StorageFailure;
    fixture.state_.requireTiming_   = GENERATE(false, true);
    const auto result{fixture.root_.shutdown()};
    REQUIRE_FALSE(result);
    CHECK(result.error().code_ == domain::ErrorCode::AudioDeviceUnavailable);
    CHECK(result.error().messageKey_ == "test.audio_timing");
    CHECK(fixture.state_.captureTimingError_ == domain::ErrorCode::AudioDeviceUnavailable);
    CHECK(fixture.state_.snapshotAvailableAtSave_ == !fixture.state_.requireTiming_);
    auto expected{std::vector(kNormalOrder.begin(), kNormalOrder.end())};
    if (fixture.state_.requireTiming_)
    {
        std::erase(expected, Step::Save);
    }
    CHECK(std::ranges::equal(fixture.state_.trace_.view(), expected));
    CHECK_FALSE(fixture.state_.storageOpen_);
    const auto repeated{fixture.root_.shutdown()};
    REQUIRE_FALSE(repeated);
    CHECK(repeated.error().messageKey_ == result.error().messageKey_);
    CHECK(std::ranges::equal(fixture.state_.trace_.view(), expected));
}

TEST_CASE("composition_root.unreconciled_transaction_skips_final_save", "[core][lifecycle]")
{
    Fixture fixture;
    REQUIRE(fixture.root_.start(kFormat));
    fixture.state_.quiesceError_    = GENERATE(domain::ErrorCode::OutcomeUnknown, domain::ErrorCode::DeadlineExceeded);
    fixture.state_.checkpointError_ = domain::ErrorCode::StorageFailure;
    const auto deadline             = domain::SteadyTimePoint::max();
    const auto result               = fixture.root_.shutdown(deadline);
    REQUIRE_FALSE(result);
    REQUIRE(result.error().code_ == *fixture.state_.quiesceError_);
    REQUIRE(result.error().messageKey_ == "test.quiesce");
    REQUIRE(fixture.state_.cancellationSeenAtQuiesce_);
    REQUIRE(fixture.state_.quiesceDeadline_ == deadline);
    REQUIRE(fixture.state_.checkpointDeadline_ == deadline);
    constexpr std::array kExpected{Step::OpenStorage, Step::StartPlugin,  Step::OpenAudio,      Step::NotifyClosing,
                                   Step::Quiesce,     Step::StopPlugin,   Step::StopAudio,      Step::CloseAudio,
                                   Step::Checkpoint,  Step::CloseStorage, Step::ReleasePlatform};
    REQUIRE(std::ranges::equal(fixture.state_.trace_.view(), kExpected));
    REQUIRE_FALSE(fixture.state_.storageOpen_);
    const auto repeated = fixture.root_.shutdown();
    REQUIRE_FALSE(repeated);
    REQUIRE(repeated.error().code_ == result.error().code_);
    REQUIRE(repeated.error().safeDetails_ == result.error().safeDetails_);
    REQUIRE(std::ranges::equal(fixture.state_.trace_.view(), kExpected));
}

TEST_CASE("composition_root.shutdown_exception_releases_resources", "[core][lifecycle]")
{
    Fixture fixture;
    REQUIRE(fixture.root_.start(kFormat).has_value());
    fixture.state_.throwOnSave_ = true;
    REQUIRE_THROWS_AS(fixture.root_.shutdown(), std::runtime_error);
    constexpr std::array kExpected{Step::OpenStorage,  Step::StartPlugin,    Step::OpenAudio, Step::NotifyClosing,
                                   Step::Quiesce,      Step::StopPlugin,     Step::Save,      Step::CloseAudio,
                                   Step::CloseStorage, Step::ReleasePlatform};
    REQUIRE_FALSE(fixture.root_.accepts_commands());
    REQUIRE_THROWS_WITH(fixture.root_.shutdown(), "test.save_exception");
    REQUIRE(std::ranges::equal(fixture.state_.trace_.view(), kExpected));
}

TEST_CASE("host logs one sanitized failure when shutdown throws", "[core][lifecycle][log]")
{
    Fixture fixture;
    REQUIRE(fixture.root_.start(kFormat).has_value());
    fixture.state_.throwOnSave_ = true;
    std::ostringstream diagnostics;
    REQUIRE_FALSE(app::run_logged_host_operation(diagnostics, app::HostOperation::Shutdown, [&] {
        return fixture.root_.shutdown(domain::SteadyTimePoint::max());
    }));
    const auto record = diagnostics.str();
    CHECK(record.ends_with("}\n"));
    CHECK(std::ranges::count(record, '\n') == 1);
    CHECK(record.contains(R"("operation":"host.shutdown","resultCode":"Internal")"));
    CHECK_FALSE(record.contains("test.save_exception"));
}

class SourceStub final : public app::ILocalTrackSource
{
public:
    using Lookup =
        std::function<domain::Result<domain::TrackId>(domain::LocalAssetId, const domain::OperationContext&)>;

    explicit SourceStub(Lookup lookup) : lookup_(std::move(lookup))
    {
    }

    domain::Result<domain::TrackId> find_track(domain::LocalAssetId            asset,
                                               const domain::OperationContext& context) override
    {
        return lookup_(asset, context);
    }

private:
    Lookup lookup_;
};

TEST_CASE("application command port correlates replies and preserves the last selected item", "[application][ports]")
{
    Fixture                    fixture;
    app::PlayerService         player;
    const app::SelectLocalItem selection{domain::LocalAssetId{domain::Uuid::random_v4()},
                                         domain::QueueItemId{domain::Uuid::random_v4()}};
    const domain::TrackId      track{domain::Uuid::random_v4()};
    const auto                 makeContext = [&] {
        return domain::OperationContext{.operationId_  = domain::OperationId{domain::Uuid::random_v4()},
                                        .deadline_     = domain::SteadyTimePoint::max(),
                                        .cancellation_ = fixture.root_.work_cancellation().child(),
                                        .retryBudget_  = {}};
    };
    auto                  request = makeContext();
    unsigned              lookups = 0;
    SourceStub            source{[&](domain::LocalAssetId asset, const domain::OperationContext& context) {
        ++lookups;
        CHECK(asset == selection.asset_);
        CHECK(context.operationId_ == request.operationId_);
        return track;
    }};
    app::PlaybackCommands commands{fixture.root_, player, source};
    const auto            early = commands.submit(selection, request);
    REQUIRE_FALSE(early.result_);
    CHECK(early.result_.error().error_.code_ == domain::ErrorCode::InvalidState);
    CHECK(early.result_.error().error_.operation_ == request.operationId_);
    REQUIRE(fixture.root_.start(kFormat));

    SECTION("unstarted and expired work never calls the source")
    {
        request.deadline_  = domain::SteadyTimePoint::min();
        const auto expired = commands.submit(selection, request);
        REQUIRE_FALSE(expired.result_);
        CHECK(expired.result_.error().error_.code_ == domain::ErrorCode::DeadlineExceeded);
        request.cancellation_.cancel();
        const auto cancelled = commands.submit(selection, request);
        REQUIRE_FALSE(cancelled.result_);
        CHECK(cancelled.result_.error().error_.code_ == domain::ErrorCode::Cancelled);
        CHECK(lookups == 0);
    }

    SECTION("successful lookup and adapter failures use the same caller")
    {
        auto selected = commands.submit(selection, request);
        REQUIRE(selected.result_);
        CHECK(selected.operation_ == request.operationId_);
        CHECK(selected.result_->currentItem_ == selection.item_);
        CHECK(selected.result_->track_ == track);
        CHECK(selected.result_->state_ == app::PlaybackState::Stopped);
        CHECK_FALSE(selected.result_->session_);
        CHECK(lookups == 1);
        const auto                 revision = selected.result_->revision_;
        const auto                 second   = makeContext();
        const app::SelectLocalItem replacement{selection.asset_, domain::QueueItemId{domain::Uuid::random_v4()}};
        const auto code = GENERATE(domain::ErrorCode::ProviderUnavailable, domain::ErrorCode::Cancelled);
        SourceStub substitute{
            [&](domain::LocalAssetId, const domain::OperationContext& ctx) -> domain::Result<domain::TrackId> {
                if (code == domain::ErrorCode::Cancelled)
                {
                    ctx.cancellation_.cancel();
                    return track;
                }
                return std::unexpected(domain::ServiceError{
                    .code_ = code, .messageKey_ = "test.source_unavailable", .retryable_ = true, .safeDetails_ = {}});
            }};
        app::PlaybackCommands substituted{fixture.root_, player, substitute};
        const auto            rejected = substituted.submit(replacement, second);
        REQUIRE_FALSE(rejected.result_);
        CHECK(rejected.operation_ == second.operationId_);
        CHECK(rejected.result_.error().error_.operation_ == second.operationId_);
        CHECK(rejected.result_.error().error_.code_ == code);
        if (code == domain::ErrorCode::ProviderUnavailable)
        {
            CHECK(rejected.result_.error().error_.retryable_);
            CHECK(rejected.result_.error().error_.messageKey_ == "test.source_unavailable");
        }
        CHECK(rejected.result_.error().snapshot_.revision_ == revision);
        CHECK(player.snapshot().currentItem_ == selection.item_);
    }

    SECTION("player command failures retain the player snapshot")
    {
        const auto reply = commands.submit(app::PlayerCommand{app::PauseCommand{}}, request);
        REQUIRE_FALSE(reply.result_);
        CHECK(reply.result_.error().error_.code_ == domain::ErrorCode::InvalidState);
        CHECK(reply.result_.error().snapshot_.state_ == app::PlaybackState::Idle);
        CHECK(lookups == 0);
    }
    REQUIRE(fixture.root_.shutdown());
    const auto closed = commands.submit(selection, request);
    REQUIRE_FALSE(closed.result_);
    CHECK(closed.result_.error().error_.code_ == domain::ErrorCode::Cancelled);
    const auto lookupsBefore = lookups;
    auto       fresh         = makeContext();
    fresh.cancellation_      = domain::CancellationToken{};
    const auto afterShutdown = commands.submit(selection, fresh);
    REQUIRE_FALSE(afterShutdown.result_);
    CHECK(afterShutdown.result_.error().error_.code_ == domain::ErrorCode::InvalidState);
    CHECK(lookups == lookupsBefore);
}

} /* namespace */
