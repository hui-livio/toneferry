#include <catch2/catch_test_macros.hpp>

import std;
import ToneFerry.Core.Application;
import ToneFerry.Core.Domain;
import ToneFerry.Platform.Arch.LocalPlaybackSession;
import ToneFerry.UI.Desktop.PlaybackViewModel;

namespace
{
namespace ui     = tone_ferry::ui::desktop;
namespace arch   = tone_ferry::platform::arch;
namespace domain = tone_ferry::core::domain;
using Status     = tone_ferry::core::application::Status;
using enum arch::LocalPlaybackState;
using enum tone_ferry::core::application::PluginViewState;

struct RecordingTransport
{
    std::vector<std::string>           commands_;
    std::optional<domain::QueueItemId> soughtItem_;
    std::uint32_t                      soughtMs_{};
    Status                             result_{};

    Status record(std::string command)
    {
        commands_.push_back(std::move(command));
        return result_;
    }

    Status open_file(std::filesystem::path path, std::string title, arch::LocalFileLifetime lifetime,
                     std::optional<std::filesystem::path> lyrics)
    {
        CHECK(path == "/selected.flac");
        CHECK(title == "Local");
        CHECK(lifetime == arch::LocalFileLifetime::UserSelection);
        CHECK_FALSE(lyrics);
        return record("open");
    }

    Status update_options(domain::PlaybackOptionsPatch patch)
    {
        CHECK(patch.muted_ == true);
        return record("mute");
    }

    Status next()
    {
        return record("next");
    }

    Status previous()
    {
        return record("previous");
    }

    Status pause()
    {
        return record("pause");
    }

    Status resume()
    {
        return record("resume");
    }

    Status stop()
    {
        return record("stop");
    }

    Status resume_restored()
    {
        return record("checkpoint");
    }

    Status play_restored_from_start()
    {
        return record("from-start");
    }

    Status seek(std::uint32_t ms, std::optional<domain::QueueItemId> item)
    {
        soughtMs_   = ms;
        soughtItem_ = item;
        return record("seek");
    }
};
}  // namespace

TEST_CASE("desktop playback views share committed state and submit item-bound intents", "[desktop-playback-vm]")
{
    RecordingTransport          port{};
    ui::PlaybackViewModel       vm{port};
    const auto&                 bottom{vm.state()};
    const auto&                 other{vm.state()};
    const domain::QueueItemId   a{domain::Uuid::random_v4()}, b{domain::Uuid::random_v4()};
    arch::LocalPlaybackSnapshot snapshot{.state_ = Idle};
    snapshot.queue_.canPlay_ = true;
    vm.apply(snapshot, Enabled);
    REQUIRE(bottom.primary_ == ui::PlaybackAction::PlayQueue);
    REQUIRE(vm.activate());
    REQUIRE(vm.open_file("/selected.flac", "Local", arch::LocalFileLifetime::UserSelection));
    REQUIRE_FALSE(bottom.canSeek_);
    snapshot.state_               = Playing;
    snapshot.durationMs_          = 5000;
    snapshot.positionMs_          = 500;
    snapshot.queue_.playbackItem_ = a;
    vm.apply(snapshot, Enabled);
    const auto dragItem{bottom.snapshot_.queue_.playbackItem_};
    REQUIRE(other.primary_ == ui::PlaybackAction::Pause);
    REQUIRE(vm.activate());
    CHECK(other.snapshot_.state_ == Playing);
    snapshot.state_ = Paused;
    vm.apply(snapshot, Enabled);
    REQUIRE(bottom.primary_ == ui::PlaybackAction::Continue);
    REQUIRE(vm.activate());
    snapshot.state_               = Playing;
    snapshot.queue_.playbackItem_ = b;
    vm.apply(snapshot, Enabled);
    REQUIRE_FALSE(vm.seek(900, dragItem));
    REQUIRE(vm.seek(1200, b));
    REQUIRE_FALSE(vm.seek(1200, b));
    CHECK(port.soughtItem_ == b);
    CHECK(port.soughtMs_ == 1200);
    CHECK(other.snapshot_.positionMs_ == 500);
    snapshot.positionMs_ = 1190;
    vm.apply(snapshot, Enabled);
    CHECK(bottom.snapshot_.positionMs_ == 1190);
    REQUIRE(vm.update_options({.muted_ = true}));
    CHECK_FALSE(other.snapshot_.options_.muted_);
    snapshot.options_.muted_ = true;
    vm.apply(snapshot, Enabled);
    CHECK(bottom.snapshot_.options_.muted_);
    REQUIRE(vm.previous());
    REQUIRE(vm.next());
    REQUIRE(vm.stop());
    CHECK(port.commands_ ==
          std::vector<std::string>{"resume", "open", "pause", "resume", "seek", "mute", "previous", "next", "stop"});
}

TEST_CASE("desktop checkpoint restore is silent and retry preserves the service error", "[desktop-playback-vm]")
{
    RecordingTransport          port{};
    ui::PlaybackViewModel       vm{port};
    arch::LocalPlaybackSnapshot snapshot{.state_ = Paused, .positionMs_ = 500, .durationMs_ = 5000};
    snapshot.queue_.playbackItem_ = domain::QueueItemId{domain::Uuid::random_v4()};
    vm.apply(snapshot, Enabled, true);
    CHECK(port.commands_.empty());
    REQUIRE(vm.state().primary_ == ui::PlaybackAction::PlayFromStart);
    REQUIRE_FALSE(vm.state().canSeek_);
    vm.apply(snapshot, Disabled);
    CHECK(vm.state().primary_ == ui::PlaybackAction::None);
    CHECK_FALSE(vm.resume_saved());
    CHECK(port.commands_.empty());
    vm.apply(snapshot, Enabled);
    port.result_ = std::unexpected(
        domain::ServiceError{.code_ = domain::ErrorCode::Busy, .messageKey_ = "test.busy", .safeDetails_ = {}});
    const auto rejected{vm.resume_saved()};
    REQUIRE_FALSE(rejected);
    CHECK(rejected.error().messageKey_ == "test.busy");
    CHECK(vm.state().primary_ == ui::PlaybackAction::PlayFromStart);
    port.result_ = {};
    REQUIRE(vm.resume_saved());
    snapshot.state_ = Opening;
    vm.apply(snapshot, Enabled);
    CHECK(vm.state().primary_ == ui::PlaybackAction::None);
    snapshot.state_      = Failed;
    snapshot.error_      = domain::ErrorCode::IntegrityFailure;
    snapshot.messageKey_ = "player.restore_media_mismatch";
    vm.apply(snapshot, Enabled);
    CHECK(vm.state().snapshot_.messageKey_ == "player.restore_media_mismatch");
    REQUIRE(vm.state().primary_ == ui::PlaybackAction::PlayFromStart);
    REQUIRE(vm.activate());
    CHECK(port.commands_ == std::vector<std::string>{"checkpoint", "checkpoint", "from-start"});
}

TEST_CASE("shared playback projection follows committed lyrics positions and ignores stale sources",
          "[desktop-playback-vm]")
{
    RecordingTransport               port;
    ui::PlaybackViewModel            vm{port};
    const arch::LocalLyricsSelection selected{domain::QueueItemId{domain::Uuid::random_v4()},
                                              domain::TrackId{domain::Uuid::random_v4()},
                                              domain::SourceId{domain::Uuid::random_v4()}};
    auto                             snapshot{
        arch::LocalPlaybackSnapshot{
                                    .state_ = Playing, .positionMs_ = 400, .durationMs_ = 1800, .lyricsSelection_ = selected}
    };
    vm.apply(snapshot, Enabled);
    const auto token{vm.begin_lyrics()};
    REQUIRE(token);
    CHECK_FALSE(vm.begin_lyrics());
    const auto document{[&](std::string_view text) {
        auto timeline{tone_ferry::core::application::LyricsTimeline::parse(text)};
        REQUIRE(timeline);
        return arch::LocalLyricsDocument{selected.item_, selected.track_, selected.source_, std::move(*timeline), -100};
    }};
    vm.complete_lyrics(*token, document("[00:00.500]first\n[00:01.000]second"));
    CHECK(vm.state().lyrics_.phase_ == ui::LyricsPhase::Ready);
    CHECK_FALSE(vm.state().lyrics_.currentLine_);
    snapshot.positionMs_ = 1100;
    vm.apply(snapshot, Enabled);
    CHECK(vm.state().lyrics_.currentLine_ == 1);
    snapshot.state_      = Seeking;
    snapshot.positionMs_ = 0;
    vm.apply(snapshot, Enabled);
    CHECK(vm.state().lyrics_.currentLine_ == 1);
    snapshot.state_      = Paused;
    snapshot.positionMs_ = 700;
    vm.apply(snapshot, Enabled);
    CHECK(vm.state().lyrics_.currentLine_ == 0);
    vm.apply(snapshot, Enabled);
    CHECK(vm.state().lyrics_.currentLine_ == 0);

    CHECK_FALSE(vm.begin_lyrics_offset(domain::kMaxLyricsOffsetMs + 1));
    CHECK_FALSE(vm.begin_lyrics_offset(-100));
    const auto edit{vm.begin_lyrics_offset(300)};
    REQUIRE(edit);
    CHECK(edit->selection_ == selected);
    CHECK_FALSE(vm.begin_lyrics_offset(500));
    CHECK(vm.state().lyrics_.document_->offsetMs_ == -100);
    CHECK(vm.state().lyrics_.currentLine_ == 0);
    const Status rejected{std::unexpected(domain::ServiceError{
        .code_ = domain::ErrorCode::StorageFailure, .messageKey_ = "test.write", .safeDetails_ = {}})};
    vm.complete_lyrics_offset(edit->token_, rejected);
    CHECK(vm.state().lyrics_.offsetFailed_);
    CHECK(vm.state().lyrics_.document_->offsetMs_ == -100);
    CHECK(vm.state().lyrics_.currentLine_ == 0);

    const auto retry{vm.begin_lyrics_offset(300)};
    REQUIRE(retry);
    vm.complete_lyrics_offset(edit->token_, {});
    CHECK(vm.lyrics_offset_pending());
    vm.complete_lyrics_offset(retry->token_, {});
    CHECK(vm.state().lyrics_.document_->offsetMs_ == 300);
    CHECK(vm.state().lyrics_.currentLine_ == 1);
    const auto lateEdit{vm.begin_lyrics_offset(0)};
    REQUIRE(lateEdit);
    CHECK_FALSE(vm.begin_lyrics());
    snapshot.lyricsSelection_->source_ = domain::SourceId{domain::Uuid::random_v4()};
    vm.apply(snapshot, Enabled);
    CHECK(vm.lyrics_offset_pending());
    vm.complete_lyrics_offset(lateEdit->token_, {});
    CHECK_FALSE(vm.lyrics_offset_pending());
    CHECK_FALSE(vm.state().lyrics_.document_);
    snapshot.lyricsSelection_ = selected;
    vm.apply(snapshot, Enabled);
    const auto old{vm.begin_lyrics()};
    REQUIRE(old);
    snapshot.lyricsSelection_->source_ = domain::SourceId{domain::Uuid::random_v4()};
    vm.apply(snapshot, Enabled);
    const auto fresh{vm.begin_lyrics()};
    REQUIRE(fresh);
    vm.complete_lyrics(*old, document("old lyrics"));
    CHECK(vm.state().lyrics_.phase_ == ui::LyricsPhase::Loading);
    CHECK_FALSE(vm.state().lyrics_.document_);
    auto plain{document("plain lyrics")};
    plain.source_ = snapshot.lyricsSelection_->source_;
    vm.complete_lyrics(*fresh, std::move(plain));
    CHECK(vm.state().lyrics_.phase_ == ui::LyricsPhase::Ready);
    CHECK_FALSE(vm.state().lyrics_.currentLine_);
    CHECK_FALSE(vm.begin_lyrics_offset(0));
    vm.apply(snapshot, Disabled);
    CHECK_FALSE(vm.state().lyrics_.document_);
    CHECK_FALSE(vm.begin_lyrics());
    CHECK(port.commands_.empty());
}
