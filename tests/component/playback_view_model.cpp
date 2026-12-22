#include <catch2/catch_test_macros.hpp>

import std;
import ToneFerry.Core.Application;
import ToneFerry.Core.Domain;
import ToneFerry.Platform.Arch.LocalPlaybackSession;
import ToneFerry.UI.Desktop.LocalRoutes;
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
                     std::optional<std::filesystem::path> lyrics, std::vector<std::filesystem::path> following)
    {
        CHECK(following.empty());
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

    Status seek_by(std::int64_t offsetMs, domain::QueueItemId item)
    {
        CHECK(offsetMs == -5000);
        soughtItem_ = item;
        return record("seek_by");
    }

    Status seek(std::uint32_t ms, std::optional<domain::QueueItemId> item)
    {
        soughtMs_   = ms;
        soughtItem_ = item;
        return record("seek");
    }
};

struct RecordingQueueTransport
{
    using Insertion = tone_ferry::core::application::QueueInsertion;
    std::vector<arch::LocalQueueRowView>                     rows_;
    std::vector<std::pair<std::string, domain::QueueItemId>> commands_;
    mutable int                                              reads_{};
    Status                                                   result_{};

    std::vector<arch::LocalQueueRowView> queue() const
    {
        ++reads_;
        return rows_;
    }

    Status play_queued(domain::QueueItemId item)
    {
        commands_.emplace_back("play", item);
        return result_;
    }

    Status clear_queue(domain::AggregateRevision)
    {
        return result_;
    }

    Status remove_queued(domain::QueueItemId item)
    {
        commands_.emplace_back("remove", item);
        return result_;
    }

    Status queue_file(std::filesystem::path, std::string, Insertion, std::optional<std::filesystem::path>)
    {
        return result_;
    }

    Status use_favorite(domain::TrackId, bool)
    {
        return result_;
    }

    Status reselect_favorite(domain::TrackId, std::filesystem::path, std::optional<std::filesystem::path>)
    {
        return result_;
    }
};

struct RecordingLyricsTransport : RecordingTransport
{
    std::vector<arch::LocalPlaybackSession::LyricsCompletion> reads_;
    ui::LyricsOffsetCompletion                                write_;
    std::optional<arch::LocalLyricsSelection>                 writtenSelection_;
    std::int32_t                                              writtenOffset_{};

    Status load_current_lyrics(arch::LocalPlaybackSession::LyricsCompletion complete)
    {
        if (result_)
            reads_.push_back(std::move(complete));
        return result_;
    }

    Status set_current_lyrics_offset(arch::LocalLyricsSelection selection, std::int32_t offset,
                                     ui::LyricsOffsetCompletion complete)
    {
        if (result_)
        {
            writtenSelection_ = selection;
            writtenOffset_    = offset;
            write_            = std::move(complete);
        }
        return result_;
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
    REQUIRE(vm.seek_by(-5000));
    REQUIRE_FALSE(vm.seek_by(-5000));
    CHECK(port.soughtItem_ == b);
    CHECK(bottom.snapshot_.positionMs_ == 1190);
    REQUIRE(vm.update_options({.muted_ = true}));
    CHECK_FALSE(other.snapshot_.options_.muted_);
    snapshot.options_.muted_ = true;
    vm.apply(snapshot, Enabled);
    CHECK(bottom.snapshot_.options_.muted_);
    REQUIRE(vm.previous());
    REQUIRE(vm.next());
    REQUIRE(vm.stop());
    CHECK(port.commands_ == std::vector<std::string>{"resume", "open", "pause", "resume", "seek", "seek_by", "mute",
                                                     "previous", "next", "stop"});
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

TEST_CASE("Local library view model settles stale receipts without refreshing the route", "[desktop-playback-vm]")
{
    ui::LibraryRequests requests;
    const auto          older{requests.begin()};
    const auto          newer{requests.begin()};
    const auto          current{requests.finish(newer)};
    CHECK(current.current_);
    CHECK_FALSE(current.idle_);

    requests.invalidate();
    const auto stale{requests.finish(older)};
    CHECK_FALSE(stale.current_);
    CHECK(stale.idle_);

    const auto rejected{requests.finish(requests.begin())};
    CHECK(rejected.current_);
    CHECK(rejected.idle_);
}

TEST_CASE("desktop queue selection is read only and activation targets committed rows", "[desktop-playback-vm]")
{
    RecordingQueueTransport   service;
    const domain::QueueItemId first{domain::Uuid::random_v4()}, second{domain::Uuid::random_v4()};
    service.rows_ = {
        {first,  "First",  {}, {}  },
        {second, "Second", {}, true}
    };
    ui::QueueViewModel       vm{service};
    arch::LocalQueueControls controls{.revision_ = 1, .editable_ = true};
    REQUIRE(vm.apply(controls));
    CHECK_FALSE(vm.apply(controls));
    CHECK(service.reads_ == 1);
    CHECK(vm.selected(0) == first);
    CHECK(vm.can_play_in_stage(0));
    CHECK_FALSE(vm.can_play_in_stage(1));
    CHECK_FALSE(vm.play_selected(-1));
    CHECK_FALSE(vm.remove_selected(2));
    CHECK(service.commands_.empty());

    const auto play{vm.play_selected(0)};
    REQUIRE(play);
    CHECK(play->has_value());
    CHECK(service.commands_ == decltype(service.commands_){
                                   {"play", first}
    });
    service.result_ = std::unexpected(
        domain::ServiceError{.code_ = domain::ErrorCode::Busy, .messageKey_ = "test.busy", .safeDetails_ = {}});
    const auto remove{vm.remove_selected(1)};
    REQUIRE(remove);
    REQUIRE_FALSE(remove->has_value());
    CHECK(remove->error().code_ == domain::ErrorCode::Busy);
    CHECK(service.commands_ == decltype(service.commands_){
                                   {"play",   first },
                                   {"remove", second}
    });
    CHECK(vm.selected(1) == second);

    controls.revision_ = 2;
    controls.editable_ = false;
    service.rows_      = {
        {second, "Second", {}, {}}
    };
    REQUIRE(vm.apply(controls));
    CHECK(vm.selected(0) == second);
    CHECK_FALSE(vm.can_play_in_stage(0));
    CHECK(service.reads_ == 2);
}

TEST_CASE("desktop lyrics intents handle synchronous rejection and ignore late service receipts",
          "[desktop-playback-vm]")
{
    using enum ui::LyricsSubmission;
    RecordingLyricsTransport         service;
    const arch::LocalLyricsSelection first{domain::QueueItemId{domain::Uuid::random_v4()},
                                           domain::TrackId{domain::Uuid::random_v4()},
                                           domain::SourceId{domain::Uuid::random_v4()}};
    auto                             second{first};
    second.source_ = domain::SourceId{domain::Uuid::random_v4()};
    arch::LocalPlaybackSnapshot snapshot{.state_ = Playing, .lyricsSelection_ = first};
    const auto                  document{[](arch::LocalLyricsSelection selection) {
        auto timeline{tone_ferry::core::application::LyricsTimeline::parse("[00:00.500]line")};
        REQUIRE(timeline);
        return arch::LocalLyricsDocument{selection.item_, selection.track_, selection.source_, std::move(*timeline),
                                         -100};
    }};

    {
        ui::PlaybackViewModel vm{service};
        vm.apply(snapshot, Enabled);
        service.result_ = std::unexpected(domain::ServiceError{
            .code_ = domain::ErrorCode::NotFound, .messageKey_ = "test.lyrics", .safeDetails_ = {}});
        CHECK(vm.request_lyrics() == Rejected);
        CHECK(service.reads_.empty());
        CHECK(vm.state().lyrics_.phase_ == ui::LyricsPhase::Missing);
        service.result_ = {};
        REQUIRE(vm.request_lyrics() == Admitted);
        CHECK(vm.request_lyrics() == Ignored);
        snapshot.lyricsSelection_ = second;
        vm.apply(snapshot, Enabled);
        REQUIRE(vm.request_lyrics() == Admitted);
        REQUIRE(service.reads_.size() == 2);
        std::move(service.reads_[0])(document(first));
        CHECK(vm.state().lyrics_.phase_ == ui::LyricsPhase::Loading);
        std::move(service.reads_[1])(document(second));
        REQUIRE(vm.state().lyrics_.document_);
        CHECK(vm.state().lyrics_.document_->source_ == second.source_);
        CHECK(vm.state().lyrics_.document_->offsetMs_ == -100);

        service.result_ = std::unexpected(domain::ServiceError{
            .code_ = domain::ErrorCode::StorageFailure, .messageKey_ = "test.offset", .safeDetails_ = {}});
        CHECK(vm.adjust_lyrics_offset(100) == Rejected);
        CHECK_FALSE(service.write_);
        CHECK(vm.state().lyrics_.offsetFailed_);
        CHECK(vm.state().lyrics_.document_->offsetMs_ == -100);
        service.result_ = {};
        REQUIRE(vm.adjust_lyrics_offset(std::numeric_limits<std::int32_t>::max()) == Admitted);
        CHECK(vm.adjust_lyrics_offset(100) == Ignored);
        CHECK(service.writtenSelection_ == second);
        CHECK(service.writtenOffset_ == domain::kMaxLyricsOffsetMs);
        REQUIRE(service.write_);
        std::exchange(service.write_, {})({});
        CHECK(vm.state().lyrics_.document_->offsetMs_ == domain::kMaxLyricsOffsetMs);

        snapshot.lyricsSelection_ = first;
        vm.apply(snapshot, Enabled);
        REQUIRE(vm.request_lyrics() == Admitted);
    }
    REQUIRE(service.reads_.size() == 3);
    std::move(service.reads_.back())(document(first));
}

TEST_CASE("desktop lyrics survive stale receipts after a rapid A to B to A switch", "[desktop-playback-vm]")
{
    RecordingLyricsTransport service;
    ui::PlaybackViewModel    vm{service};
    const auto               selection{[] {
        return arch::LocalLyricsSelection{domain::QueueItemId{domain::Uuid::random_v4()},
                                          domain::TrackId{domain::Uuid::random_v4()},
                                          domain::SourceId{domain::Uuid::random_v4()}};
    }};
    const auto               first{selection()};
    const auto               second{selection()};
    for (const auto& track : {first, second, first})
    {
        arch::LocalPlaybackSnapshot snapshot{
            .state_ = Playing, .positionMs_ = 800, .durationMs_ = 1800, .lyricsSelection_ = track};
        snapshot.queue_.playbackItem_ = track.item_;
        vm.apply(snapshot, Enabled);
        REQUIRE(vm.request_lyrics() == ui::LyricsSubmission::Admitted);
    }
    REQUIRE(service.reads_.size() == 3);
    const auto& lyrics{vm.state().lyrics_};
    const auto  revision{lyrics.revision_};
    const auto  document{[&](std::string_view text) {
        auto timeline{tone_ferry::core::application::LyricsTimeline::parse(text)};
        REQUIRE(timeline);
        return arch::LocalLyricsDocument{first.item_, first.track_, first.source_, std::move(*timeline), 0};
    }};

    /* en: Both A requests share all identifiers. Only the request revision distinguishes the old result.
       zh_CN: 两次 A 请求的所有标识相同，只有请求版本能区分旧结果。 */
    std::move(service.reads_[0])(document("obsolete"));
    REQUIRE(lyrics.phase_ == ui::LyricsPhase::Loading);
    CHECK_FALSE(lyrics.document_);
    std::move(service.reads_[2])(document("[00:00.500]fresh"));
    REQUIRE(lyrics.phase_ == ui::LyricsPhase::Ready);
    REQUIRE(lyrics.currentLine_ == 0);
    std::move(service.reads_[1])(std::unexpected(
        domain::ServiceError{.code_ = domain::ErrorCode::NotFound, .messageKey_ = "test.lyrics", .safeDetails_ = {}}));
    CHECK(lyrics.revision_ == revision);
    CHECK(lyrics.phase_ == ui::LyricsPhase::Ready);
    REQUIRE(lyrics.document_);
    CHECK(lyrics.document_->item_ == first.item_);
    CHECK(lyrics.currentLine_ == 0);
}

TEST_CASE("font and appearance share one settings write until rejection or completion", "[desktop-playback-vm]")
{
    ui::SettingsViewModel settings;
    using enum ui::SettingsViewModel::Outcome;
    CHECK_FALSE(settings.begin_font_scale(std::nullopt, 125));
    CHECK_FALSE(settings.begin_font_scale(100, 100));
    REQUIRE(settings.begin_font_scale(100, 125));
    CHECK_FALSE(settings.begin_appearance());
    CHECK_FALSE(settings.begin_font_scale(100, 150));
    CHECK(settings.finish(std::unexpected(domain::ServiceError{
              .code_ = domain::ErrorCode::StorageFailure, .messageKey_ = "test.write", .safeDetails_ = {}})) == Failed);
    REQUIRE(settings.begin_appearance());
    CHECK_FALSE(settings.begin_font_scale(100, 125));
    CHECK(settings.finish(std::unexpected(domain::ServiceError{
              .code_ = domain::ErrorCode::Conflict, .messageKey_ = "test.conflict", .safeDetails_ = {}})) == Conflict);
    REQUIRE(settings.begin_font_scale(150, 125));
    CHECK(settings.finish({}) == Saved);
}

TEST_CASE("desktop search keeps stable identities across library receipts and queue reorder", "[desktop-playback-vm]")
{
    ui::SearchViewModel                  search;
    const domain::QueueItemId            first{domain::Uuid::random_v4()}, second{domain::Uuid::random_v4()};
    const domain::TrackId                favorite{domain::Uuid::random_v4()}, recent{domain::Uuid::random_v4()};
    std::vector<arch::LocalQueueRowView> rows{
        {first,  "same"},
        {second, "same"}
    };
    domain::LocalLibrarySnapshot library;
    library.favorites_.push_back({favorite, "same"});
    library.recentPlays_ = {
        {favorite, "same"},
        {recent,   "same"},
        {recent,   "same"}
    };
    const auto filter{[&] { return search.filter(rows, [](std::string_view title) { return title == "same"; }); }};
    search.begin_library(1, false);
    REQUIRE(filter().size() == 2);
    REQUIRE(search.apply_library(1, library));
    const auto results{filter()};
    REQUIRE(results.size() == 4);
    const auto firstKey{results[0].key_};
    const auto favoriteKey{results[2].key_};
    const auto recentKey{results[3].key_};
    CHECK(firstKey != results[1].key_);
    std::ranges::reverse(rows);
    REQUIRE(search.resolve(firstKey, rows));
    CHECK(std::get<int>(*search.resolve(firstKey, rows)) == 1);
    rows.back().unavailable_ = true;
    CHECK_FALSE(search.resolve(firstKey, rows));
    REQUIRE(search.resolve(favoriteKey, rows));
    CHECK(std::get<domain::TrackId>(*search.resolve(favoriteKey, rows)) == favorite);
    REQUIRE(search.resolve(recentKey, rows));
    CHECK(std::holds_alternative<std::monostate>(*search.resolve(recentKey, rows)));
    search.begin_library(2, true);
    CHECK_FALSE(search.apply_library(1, library));
    CHECK_FALSE(search.resolve(recentKey, rows));
    library.recordPlayHistory_ = false;
    library.favorites_.clear();
    REQUIRE(search.apply_library(2, library));
    CHECK(filter().size() == 1);
    CHECK_FALSE(search.resolve(favoriteKey, rows));
    CHECK_FALSE(search.resolve(recentKey, rows));
}

TEST_CASE("RAL-RACE-02 switching tracks clears lyrics and rejects late highlights", "[desktop-playback-vm]")
{
    RecordingLyricsTransport service;
    ui::PlaybackViewModel    vm{service};
    const auto               selectTrack{[&] {
        const arch::LocalLyricsSelection track{domain::QueueItemId{domain::Uuid::random_v4()},
                                               domain::TrackId{domain::Uuid::random_v4()},
                                               domain::SourceId{domain::Uuid::random_v4()}};
        arch::LocalPlaybackSnapshot      snapshot{
            .state_ = Playing, .positionMs_ = 800, .durationMs_ = 1800, .lyricsSelection_ = track};
        snapshot.queue_.playbackItem_ = track.item_;
        vm.apply(snapshot, Enabled);
        REQUIRE(vm.request_lyrics() == ui::LyricsSubmission::Admitted);
        return track;
    }};
    const auto               first{selectTrack()};
    REQUIRE(service.reads_.size() == 1);
    const auto  makeDocument{[&first] {
        auto timeline{tone_ferry::core::application::LyricsTimeline::parse("[00:00.500]first")};
        REQUIRE(timeline);
        return arch::LocalLyricsDocument{first.item_, first.track_, first.source_, std::move(*timeline), 0};
    }};
    const auto& lyrics{vm.state().lyrics_};
    SECTION("C completes before F")
    {
        std::move(service.reads_[0])(makeDocument());
        REQUIRE(lyrics.document_);
        REQUIRE(lyrics.currentLine_ == 0);
        selectTrack();
    }
    SECTION("C completes while F is loading")
    {
        selectTrack();
        const auto revision{lyrics.revision_};
        std::move(service.reads_[0])(makeDocument());
        CHECK(lyrics.revision_ == revision);
    }
    CHECK(lyrics.phase_ == ui::LyricsPhase::Loading);
    CHECK_FALSE(lyrics.document_);
    CHECK_FALSE(lyrics.currentLine_);
}
