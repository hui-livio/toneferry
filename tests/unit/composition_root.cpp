#include "toneferry/core/application/composition_root.hpp"

#include "mock_audio_output.hpp"

#include <catch2/catch_test_macros.hpp>
#include <catch2/matchers/catch_matchers.hpp>

#include <algorithm>
#include <array>
#include <memory>
#include <span>
#include <stdexcept>
#include <string_view>
#include <utility>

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
    Trace                 trace;
    app::CompositionRoot* root                      = nullptr;
    bool                  failPluginStart           = false;
    bool                  failSave                  = false;
    bool                  failStop                  = false;
    bool                  failCheckpoint            = false;
    bool                  throwOnSave               = false;
    bool                  storageOpen               = false;
    bool                  admissionClosedAtNotice   = false;
    bool                  cancellationSeenAtQuiesce = false;
    bool                  snapshotAvailableAtSave   = false;
    bool                  commandRejectedDuringSave = false;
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
    void quiesceWork() noexcept override {
        state_.trace.record(Step::Quiesce);
        state_.cancellationSeenAtQuiesce = state_.root->workCancellation().isCancelled();
    }
    [[nodiscard]] app::Status savePlaybackState(const audio::IAudioOutput& output) override {
        state_.trace.record(Step::Save);
        state_.snapshotAvailableAtSave   = state_.storageOpen && output.queryTiming().has_value();
        bool       called                = false;
        const auto result                = state_.root->dispatch([&] {
            called = true;
            return app::Status{};
        });
        state_.commandRejectedDuringSave = !called && !result && result.error().code == domain::ErrorCode::InvalidState;
        if (state_.throwOnSave) {
            throw std::runtime_error("test.save_exception");
        }
        if (state_.failSave) {
            return failure(domain::ErrorCode::StorageFailure, "test.save");
        }
        return {};
    }
    [[nodiscard]] app::Status checkpointStorage() override {
        state_.trace.record(Step::Checkpoint);
        if (state_.failCheckpoint) {
            return failure(domain::ErrorCode::StorageFailure, "test.checkpoint");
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
    fixture.state.failSave       = true;
    fixture.state.failStop       = true;
    fixture.state.failCheckpoint = true;
    const auto result            = fixture.root.shutdown();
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

}  // namespace
