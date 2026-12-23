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

bool wait_for(auto predicate, std::chrono::seconds timeout = 5s, std::chrono::milliseconds interval = 10ms)
{
    const auto deadline{std::chrono::steady_clock::now() + timeout};
    do
    {
        if (predicate())
            return true;
        std::this_thread::sleep_for(interval);
    }
    while (std::chrono::steady_clock::now() < deadline);
    return false;
}

arch::LocalPlaybackSession make_session(bool supervised = false)
{
    if (!supervised)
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
        REQUIRE(wait_for([&] {
            auto linked{session.linked_device()};
            return linked && linked->deviceId_ == target && follows(target);
        }));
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

TEST_CASE("T10 follows the system default in both directions", "[.][pw-follow-evidence]")
{
    const auto* initial{std::getenv("TONEFERRY_ROUTE_INITIAL")};
    const auto* alternate{std::getenv("TONEFERRY_ROUTE_ALTERNATE")};
    const auto* sample{std::getenv("TONEFERRY_ROUTE_SAMPLE")};
    REQUIRE(initial);
    REQUIRE(alternate);
    REQUIRE(sample);
    REQUIRE(std::string_view{initial} != alternate);
    const auto probe{arch::make_pipewire_audio_output()};
    const auto follows = [&](std::string_view name) {
        const auto output{probe->default_device()};
        return output && output->deviceId_ == name;
    };
    REQUIRE(follows(initial));
    auto session{make_session(true)};
    REQUIRE(session.start());
    REQUIRE(session.open_file(sample, "T10", arch::LocalFileLifetime::TemporarySample));
    REQUIRE(wait_for([&] { return session.poll().state_ == State::Playing; }));
    std::uint32_t last{};
    const auto    observe = [&](std::string_view target, std::string_view phase) {
        /* en: Count progress only while the requested default is stable. Track continuity even during migration.
         * zh_CN: 仅在目标默认设备稳定期间累计进度，迁移时仍检查播放位置连续性。 */
        std::optional<std::uint32_t> start;
        const auto                   complete = wait_for(
            [&] {
                const auto view{session.poll()};
                REQUIRE(view.state_ == State::Playing);
                REQUIRE_FALSE(view.error_);
                REQUIRE(view.positionMs_ >= last);
                last = view.positionMs_;
                if (!follows(target))
                {
                    start.reset();
                    return false;
                }
                if (!start)
                    start = last;
                return last - *start > (phase == "returned" ? 2200U : 250U);
            },
            25s, 50ms);
        REQUIRE(complete);
        std::cout << "T10 " << phase << ' ' << last << std::endl;
    };
    observe(initial, "initial");
    observe(alternate, "switched");
    observe(initial, "returned");
    /* en: Hold the stream until the supervisor captures the final links.
     * zh_CN: 保持流打开，等待监督脚本采集最后一次链接。 */
    std::string command;
    REQUIRE(std::getline(std::cin, command));
    REQUIRE(command == "captured");
    REQUIRE(session.shutdown());
}

TEST_CASE("T10 records fixed route interruption and natural track end", "[.][pw-evidence]")
{
    const auto* device{std::getenv("TONEFERRY_ROUTE_DEVICE")};
    const auto* sample{std::getenv("TONEFERRY_ROUTE_SAMPLE")};
    REQUIRE(device);
    REQUIRE(sample);
    const auto probe{arch::make_pipewire_audio_output()};
    const auto matches = [&] {
        return std::ranges::count(probe->enumerate_devices(), device, &audio::OutputDeviceView::deviceId_);
    };
    REQUIRE(matches() == 1);
    auto session{make_session(true)};
    REQUIRE(session.start({audio::DeviceRouteMode::Fixed, device}));
    REQUIRE(session.open_file(sample, "T10", arch::LocalFileLifetime::TemporarySample));
    REQUIRE(wait_for([&] { return session.poll().positionMs_ >= 200; }));
    const auto start{session.poll()};
    REQUIRE(start.state_ == State::Playing);
    REQUIRE(start.durationMs_ > 0);
    std::cout << "T10 playing " << start.positionMs_ << std::endl;
    REQUIRE(wait_for(
        [&] {
            const auto view{session.poll()};
            return view.state_ == State::Paused && view.error_ == ErrorCode::AudioDeviceUnavailable;
        },
        20s));
    const auto position{session.poll().positionMs_};
    REQUIRE(position >= start.positionMs_);
    REQUIRE(matches() == 0);
    std::cout << "T10 detached " << position << std::endl;
    REQUIRE(wait_for([&] { return matches() == 1; }, 60s, 200ms));
    /* en: The supervisor checks the replacement identity before allowing an explicit resume.
     * zh_CN: 监督脚本在允许显式继续之前核对重连设备的身份。 */
    std::cout << "T10 present " << position << std::endl;
    std::string command;
    REQUIRE(std::getline(std::cin, command));
    REQUIRE(command == "resume");
    const auto retained{session.poll()};
    REQUIRE(retained.state_ == State::Paused);
    REQUIRE(retained.error_ == ErrorCode::AudioDeviceUnavailable);
    REQUIRE(retained.positionMs_ == position);
    REQUIRE(session.resume());
    REQUIRE(wait_for([&] {
        const auto view{session.poll()};
        return view.state_ == State::Playing && !view.error_ && view.positionMs_ > position;
    }));
    std::cout << "T10 resumed " << session.poll().positionMs_ << std::endl;
    auto last{position};
    REQUIRE(wait_for(
        [&] {
            const auto view{session.poll()};
            if (view.state_ == State::Playing)
                last = view.positionMs_;
            return view.state_ == State::Finished && !view.error_;
        },
        25s));
    REQUIRE(last + 100 >= start.durationMs_);
    REQUIRE(session.shutdown());
    std::cout << "T10 finished " << last << std::endl;
}
} /* namespace */
