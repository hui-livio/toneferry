#include <catch2/catch_test_macros.hpp>

import std;
import ToneFerry.Core.Domain;
import ToneFerry.Core.Application;
import ToneFerry.Platform.Arch.Mpris;
import ToneFerry.Platform.Arch.MediaControl;
import ToneFerry.Platform.Arch.LocalPlaybackSession;

namespace
{
namespace arch   = tone_ferry::platform::arch;
namespace app    = tone_ferry::core::application;
namespace domain = tone_ferry::core::domain;

TEST_CASE("DESKTOP-03 resolves protocol offsets before rounding or overflowing", "[media-control]")
{
    using enum arch::MprisAction;
    const domain::QueueItemId item{domain::Uuid::random_v4()};
    arch::MprisState          state{
        .item_ = item, .durationMs_ = 2000, .positionMs_ = 1500, .canSeek_ = true, .canGoNext_ = true};
    auto relative{
        [&](std::int64_t delta) { return arch::resolve_media_seek(state, {.action_ = Seek, .microseconds_ = delta}); }};
    auto absolute{[&](std::int64_t value) {
        return arch::resolve_media_seek(state, {.action_ = SetPosition, .microseconds_ = value, .item_ = item});
    }};
    using Number = std::numeric_limits<std::int64_t>;
    CHECK(std::get<app::SeekCommand>(relative(Number::min())).positionMs_ == 0);
    CHECK(std::get<app::SeekCommand>(relative(-1)).positionMs_ == 1499);
    CHECK(std::get<app::SeekCommand>(relative(500000)).positionMs_ == 2000);
    CHECK(std::get<app::SeekCommand>(relative(500000)).expectedItem_ == item);
    CHECK(std::holds_alternative<app::NextCommand>(relative(500001)));
    CHECK(std::holds_alternative<app::NextCommand>(relative(Number::max())));
    CHECK(std::holds_alternative<std::monostate>(absolute(2000001)));
    CHECK(std::holds_alternative<std::monostate>(absolute(-1)));
    CHECK(std::get<app::SeekCommand>(absolute(2000000)).positionMs_ == 2000);
    state.canGoNext_ = false;
    CHECK(std::holds_alternative<std::monostate>(relative(500001)));
    state.durationMs_.reset();
    CHECK(std::get<app::SeekCommand>(relative(500001)).positionMs_ == 2000);
    CHECK(std::holds_alternative<std::monostate>(relative(Number::max())));
    constexpr auto maxMs{std::numeric_limits<std::uint32_t>::max()};
    CHECK(std::get<app::SeekCommand>(absolute(1000LL * maxMs + 999)).positionMs_ == maxMs);
    CHECK(std::holds_alternative<std::monostate>(absolute(1000LL * maxMs + 1000)));
    state.item_ = domain::QueueItemId{domain::Uuid::random_v4()};
    CHECK(std::holds_alternative<std::monostate>(absolute(1234)));
    state.canSeek_ = false;
    CHECK(std::holds_alternative<std::monostate>(relative(42)));
    state.canSeek_ = true;
    state.item_.reset();
    CHECK(std::holds_alternative<std::monostate>(relative(42)));
}

TEST_CASE("DESKTOP-10 interim media status follows intent and preserves committed gain", "[media-control]")
{
    using enum app::PlaybackState;
    arch::LocalMediaSnapshot raw{
        .playback_ = app::PlaybackSnapshot::idle(), .title_ = "song.flac", .canControl_ = true};
    raw.playback_.volume_ = 0.6F;
    raw.playback_.muted_  = true;
    for (const auto phase : {Idle, Stopped, Failed, Resolving, Buffering, Switching, Seeking, Playing, Paused, Ended})
    {
        raw.playback_.state_ = phase;
        for (const auto intent : {app::PlaybackIntent::Play, app::PlaybackIntent::Pause})
        {
            raw.playback_.intent_ = intent;
            const auto view{arch::project_media_state(raw)};
            const auto expected{phase == Idle || phase == Stopped || phase == Failed      ? arch::MprisStatus::Stopped
                                : phase == Playing || phase == Ended                      ? arch::MprisStatus::Playing
                                : phase == Paused || intent == app::PlaybackIntent::Pause ? arch::MprisStatus::Paused
                                                                                          : arch::MprisStatus::Playing};
            CHECK(view.status_ == expected);
            CHECK(view.options_.muted_);
            CHECK(view.options_.volume_ == 0.6F);
            CHECK(view.title_ == "song.flac");
        }
    }
}
} /* namespace */
