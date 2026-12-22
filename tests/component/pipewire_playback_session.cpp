#include <catch2/catch_test_macros.hpp>

import std;
import ToneFerry.Core.Audio;
import ToneFerry.Core.Domain;
import ToneFerry.Platform.Arch.PipeWireAudioOutput;
import ToneFerry.Platform.Arch.LocalPlaybackSession;
import ToneFerry.Test.OfficialPluginFixture;

namespace
{
namespace arch    = tone_ferry::platform::arch;
namespace audio   = tone_ferry::core::audio;
namespace fixture = tone_ferry::test::official_plugin;
using tone_ferry::core::domain::ErrorCode;
using State = arch::LocalPlaybackState;
using namespace std::chrono_literals;

bool wait_for(auto predicate)
{
    const auto deadline{std::chrono::steady_clock::now() + 5s};
    do
    {
        if (predicate())
            return true;
        std::this_thread::sleep_for(10ms);
    }
    while (std::chrono::steady_clock::now() < deadline);
    return false;
}

arch::LocalPlaybackSession make_session()
{
    REQUIRE(std::getenv("TONEFERRY_TEST_PIPEWIRE_SOCKET") != nullptr);
    const fixture::FixtureKey key{1};
    std::ifstream             provider{TONE_FERRY_PROVIDER, std::ios::binary};
    REQUIRE(provider);
    const std::string    code{std::istreambuf_iterator<char>{provider}, {}};
    const fixture::Files files{
        {"index.js", code}
    };
    auto archive{fixture::archive_bytes(fixture::sign_files(key, files))};
    return {TONE_FERRY_WORKER, std::move(archive), key.publicKey_, arch::make_pipewire_audio_output()};
}

TEST_CASE("Fixed session keeps the consumed position until explicit reconnect", "[pw-route]")
{
    auto                         session{make_session()};
    const auto                   probe{arch::make_pipewire_audio_output()};
    const audio::DeviceSelection fixed{audio::DeviceRouteMode::Fixed, "toneferry_headphones"};
    const auto                   present = [&] {
        return std::ranges::contains(probe->enumerate_devices(), fixed.deviceId_, &audio::OutputDeviceView::deviceId_);
    };
    REQUIRE(wait_for(present));
    REQUIRE(session.start(fixed));
    auto pending{make_session()};
    REQUIRE(pending.start(fixed));
    REQUIRE(session.open_file(TONE_FERRY_SAMPLE, "Sample", arch::LocalFileLifetime::TemporarySample));
    REQUIRE(wait_for([&] { return session.poll().positionMs_ >= 200; }));
    const auto playing{session.poll()};
    REQUIRE(playing.state_ == State::Playing);
    std::ofstream{"playing"} << "ready";
    const auto interrupted = [&] {
        const auto view{session.poll()};
        return view.state_ == State::Paused && view.error_ == ErrorCode::AudioDeviceUnavailable;
    };
    REQUIRE(wait_for(interrupted));
    const auto position{session.poll().positionMs_};
    CHECK(position >= playing.positionMs_);
    REQUIRE(session.resume());
    REQUIRE(wait_for(interrupted));
    CHECK(session.poll().positionMs_ == position);
    /* en: This selection reaches Audio after removal, before the first PCM receipt.
     * zh_CN: 此次选曲在设备移除后到达 Audio，此时还没有首帧回执。 */
    REQUIRE(pending.open_file(TONE_FERRY_SAMPLE, "Pending", arch::LocalFileLifetime::TemporarySample));
    REQUIRE(wait_for([&] { return pending.poll().error_ == ErrorCode::AudioDeviceUnavailable; }));
    REQUIRE(pending.poll().state_ == State::Paused);
    CHECK(pending.poll().positionMs_ == 0);
    std::ofstream{"detached"} << "ready";
    REQUIRE(wait_for(present));
    /* en: A new node with the same name must not inherit permission to play.
     * zh_CN: 同名的新节点不能继承播放许可。 */
    for (int poll{}; poll < 10; ++poll)
    {
        REQUIRE(interrupted());
        CHECK(session.poll().positionMs_ == position);
        std::this_thread::sleep_for(10ms);
    }
    REQUIRE(session.resume());
    REQUIRE(wait_for([&] {
        const auto view{session.poll()};
        return view.state_ == State::Playing && !view.error_ && view.positionMs_ > position;
    }));
    REQUIRE(session.shutdown());
    REQUIRE(pending.poll().state_ == State::Paused);
    REQUIRE(pending.resume());
    REQUIRE(wait_for([&] { return pending.poll().positionMs_ > 0; }));
    REQUIRE(pending.shutdown());
}

TEST_CASE("Following the default keeps session progress through policy change and removal", "[pw-default]")
{
    auto       session{make_session()};
    const auto probe{arch::make_pipewire_audio_output()};
    const auto follows = [&](std::string_view name) {
        const auto output{probe->default_device()};
        return output && output->deviceId_ == name;
    };
    REQUIRE(wait_for([&] { return follows("toneferry_ci"); }));
    REQUIRE(session.start());
    REQUIRE(session.open_file(TONE_FERRY_SAMPLE, "Sample", arch::LocalFileLifetime::TemporarySample));
    REQUIRE(wait_for([&] { return session.poll().positionMs_ >= 200; }));
    std::ofstream{"default-playing"} << "ready";
    for (const std::string_view target : {"toneferry_headphones", "toneferry_ci"})
    {
        CAPTURE(target);
        REQUIRE(wait_for([&] { return follows(target); }));
        const auto position{session.poll().positionMs_};
        REQUIRE(wait_for([&] {
            const auto view{session.poll()};
            return view.state_ == State::Playing && !view.error_ && view.positionMs_ > position + 250;
        }));
        if (target == "toneferry_headphones")
            std::ofstream{"default-switched"} << "ready";
    }
    REQUIRE(session.shutdown());
}
} /* namespace */
