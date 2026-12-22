#include <catch2/catch_test_macros.hpp>
#include <stdlib.h>

import std;
import ToneFerry.Core.Data;
import ToneFerry.Core.Domain;
import ToneFerry.Platform.Arch.InstanceLock;

namespace
{
namespace data   = tone_ferry::core::data;
namespace domain = tone_ferry::core::domain;
namespace fs     = std::filesystem;

struct SearchDirectory
{
    fs::path root_;

    SearchDirectory()
    {
        auto pattern{(fs::temp_directory_path() / "toneferry-search-XXXXXX").string()};
        REQUIRE(::mkdtemp(pattern.data()) != nullptr);
        root_ = pattern;
    }

    ~SearchDirectory()
    {
        std::error_code ignored;
        fs::remove_all(root_, ignored);
    }

    SearchDirectory(const SearchDirectory&)            = delete;
    SearchDirectory& operator=(const SearchDirectory&) = delete;
};

domain::OperationContext search_request()
{
    return {.operationId_ = domain::OperationId{domain::Uuid::random_v4()},
            .deadline_    = domain::SteadyTimePoint::clock::now() + std::chrono::seconds{10},
            .cancellation_{},
            .retryBudget_{},
            .provider_ = domain::ProviderId{"toneferry.local-file"}};
}

TEST_CASE("S4-B2 authorized search preserves source pages and metadata after queue removal and restart",
          "[database][local-search]")
{
    const SearchDirectory directory;
    const auto            path{directory.root_ / "toneferry"};
    const auto            lock{tone_ferry::platform::arch::InstanceLock::acquire(path)};
    REQUIRE(lock);
    const auto                 request{search_request()};
    const auto&                owner{*request.provider_};
    const domain::LocalAssetId first{*domain::Uuid::parse("10000000-0000-4000-8000-000000000001")};
    const domain::LocalAssetId last{*domain::Uuid::parse("20000000-0000-4000-8000-000000000002")};
    {
        const auto opened{data::DatabaseService::open(path)};
        REQUIRE(opened);
        auto& db{**opened};
        for (const auto asset : {last, first})
        {
            REQUIRE(db.stage_local_asset(asset, owner,
                                         {directory.root_ / "private" / "海.flac", "海.flac", "1", "2", 100, 0}));
            REQUIRE(db.change_local_asset(asset, owner, data::LocalAssetChange::Activate));
        }
        const data::LocalQueueItem head{domain::QueueItemId{domain::Uuid::random_v4()},
                                        domain::TrackId{domain::Uuid::random_v4()}};
        const std::array           metadata{
            data::LocalTrackMetadata{},
            data::LocalTrackMetadata{"海岸", {"乙", "甲"}, "100%_合辑"}
        };
        for (const auto& invalid : {
                 std::vector<data::LocalTrackMetadata>{metadata.front()},
                 std::vector<data::LocalTrackMetadata>{{}, {"title", {""}, ""}},
                 std::vector<data::LocalTrackMetadata>{{}, {std::string(1025, 'x'), {}, ""}}
        })
        {
            const auto rejected{db.insert_local_playback(head, last, domain::SourceId{last.value()}, owner, 0,
                                                         request.deadline_, {}, data::LocalQueueInsertMode::PlayNow,
                                                         std::array{first}, invalid)};
            REQUIRE_FALSE(rejected);
            CHECK(rejected.error().code_ == domain::ErrorCode::InvalidArgument);
        }
        REQUIRE(db.insert_local_playback(head, last, domain::SourceId{last.value()}, owner, 0, request.deadline_, {},
                                         data::LocalQueueInsertMode::PlayNow, std::array{first}, metadata));
        REQUIRE(db.clear_local_queue(1, request.deadline_));
    }
    const auto opened{data::DatabaseService::open(path)};
    REQUIRE(opened);
    auto&      db{**opened};
    const auto page{db.search_local_sources("海", 1, request)};
    REQUIRE(page);
    REQUIRE(page->items_.size() == 1);
    CHECK(page->items_[0].stableId_ == first);
    CHECK(page->items_[0].title_ == "海岸");
    CHECK(page->items_[0].artists_ == std::vector<std::string>{"乙", "甲"});
    CHECK(page->items_[0].album_ == "100%_合辑");
    REQUIRE(page->next_ == first);
    const auto tail{db.search_local_sources("海", 1, request, page->next_)};
    REQUIRE(tail);
    REQUIRE(tail->items_.size() == 1);
    CHECK(tail->items_[0].stableId_ == last);
    CHECK(tail->items_[0].title_ == "海.flac");
    CHECK(tail->items_[0].artists_.empty());
    CHECK_FALSE(tail->items_[0].album_);
    CHECK_FALSE(tail->next_);

    for (const auto query : {"甲", "%_"})
    {
        const auto match{db.search_local_sources(query, 100, request)};
        REQUIRE(match);
        REQUIRE(match->items_.size() == 1);
        CHECK(match->items_[0].stableId_ == first);
        CHECK(match->items_[0].artists_.size() == 2);
    }
    CHECK(db.search_local_sources(".flac", 1, request).value().items_.size() == 1);
    CHECK(db.search_local_sources("private", 1, request).value().items_.empty());
    auto other{request};
    other.provider_ = domain::ProviderId{"test.other"};
    CHECK(db.search_local_sources("海", 1, other).value().items_.empty());
    const auto before{db.load_local_queue()};
    REQUIRE(before);
    const domain::QueueItemId item{domain::Uuid::random_v4()};
    const auto                selected{db.play_local_source(first, item, before->revision_, request)};
    REQUIRE(selected);
    REQUIRE(selected->current_ == item);
    REQUIRE(selected->items_.size() == 1);
    REQUIRE(selected->selection_);
    CHECK(selected->selection_->stableId_ == first.value().to_string());
    CHECK(selected->items_.front().title_ == "海岸");
    const domain::QueueItemId next{domain::Uuid::random_v4()};
    const auto                stale{db.play_local_source(first, next, before->revision_, request)};
    REQUIRE_FALSE(stale);
    CHECK(stale.error().code_ == domain::ErrorCode::Conflict);
    CHECK_FALSE(db.play_local_source(first, next, selected->revision_, other));
    REQUIRE(db.change_local_asset(last, owner, data::LocalAssetChange::Revoke));
    const auto revoked{db.play_local_source(last, next, selected->revision_, request)};
    REQUIRE_FALSE(revoked);
    CHECK(revoked.error().code_ == domain::ErrorCode::Forbidden);
    const auto unchanged{db.load_local_queue()};
    REQUIRE(unchanged);
    CHECK(unchanged->current_ == item);
    CHECK(unchanged->revision_ == selected->revision_);
    CHECK(db.search_local_sources("海", 1, request, page->next_).value().items_.empty());
    REQUIRE(db.change_local_asset(last, owner, data::LocalAssetChange::FinishRevocation));
    CHECK_FALSE(db.search_local_sources("海", 1, request).value().next_);
}

TEST_CASE("S4-B2 authorized search rejects invalid scopes, bad pages and inactive operations",
          "[database][local-search]")
{
    const SearchDirectory directory;
    const auto            path{directory.root_ / "toneferry"};
    const auto            lock{tone_ferry::platform::arch::InstanceLock::acquire(path)};
    REQUIRE(lock);
    const auto opened{data::DatabaseService::open(path)};
    REQUIRE(opened);
    auto&      db{**opened};
    auto       request{search_request()};
    const auto rejected{[&](std::string_view query, std::uint32_t limit, domain::ErrorCode expected) {
        const auto result{db.search_local_sources(query, limit, request)};
        REQUIRE_FALSE(result);
        CHECK(result.error().code_ == expected);
    }};
    for (const auto query : {
             std::string_view{},
             std::string_view{" \t"},
             std::string_view{"a\0b", 3}
    })
        rejected(query, 1, domain::ErrorCode::InvalidArgument);
    rejected("a", 0, domain::ErrorCode::InvalidArgument);
    rejected("a", 101, domain::ErrorCode::InvalidArgument);
    request.account_ = domain::AccountId{domain::Uuid::random_v4()};
    rejected("a", 1, domain::ErrorCode::Forbidden);
    request.account_.reset();
    request.provider_.reset();
    rejected("a", 1, domain::ErrorCode::Forbidden);
    request           = search_request();
    request.deadline_ = domain::SteadyTimePoint::min();
    rejected("a", 1, domain::ErrorCode::DeadlineExceeded);
    request = search_request();
    request.cancellation_.cancel();
    rejected("a", 1, domain::ErrorCode::Cancelled);
    CHECK(db.search_local_sources("a", 1, search_request()).value().items_.empty());
}
} /* namespace */
