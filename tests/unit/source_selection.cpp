#include <catch2/catch_test_macros.hpp>

import std;
import ToneFerry.Core.Application;
import ToneFerry.Core.Domain;
import ToneFerry.Test.VirtualClock;
import ToneFerry.UI.Presentation;

namespace
{
using namespace std::chrono_literals;
namespace app    = tone_ferry::core::application;
namespace domain = tone_ferry::core::domain;
using Grade      = app::SourceGrade;

app::ProviderReplyScope test_scope()
{
    return {domain::OperationId{domain::Uuid::random_v4()}, domain::ProviderId{"test"}, std::nullopt, 0};
}

TEST_CASE("initial selection waits only for improvements and seals at the probe cutoff", "[application][selection]")
{
    tone_ferry::test::VirtualClock        clock;
    const auto                            deadline = clock.now() + 100ms;
    const auto                            scope    = test_scope();
    const std::array<app::SourceProbe, 2> probes{
        {{scope, Grade::HighFull}, {scope, Grade::LosslessFull}}
    };
    app::InitialSourceSelection selector{probes, deadline, domain::CancellationToken{}.observe()};
    REQUIRE(selector.confirm(0, scope, Grade::HighFull, clock.now()));
    REQUIRE_FALSE(selector.poll(clock.now()).complete_);
    SECTION("better full recording confirmed before cutoff wins")
    {
        clock.advance_by(99ms);
        REQUIRE(selector.confirm(1, scope, Grade::LosslessFull, clock.now()));
        CHECK(selector.poll(clock.now()).winner_ == 1);
    }
    SECTION("confirmation at the cutoff cannot displace a playable result even before timer delivery")
    {
        clock.advance_by(100ms);
        CHECK_FALSE(selector.confirm(1, scope, Grade::LosslessFull, clock.now()));
        CHECK(selector.poll(clock.now()).winner_ == 0);
    }
    SECTION("confirmed preview never outranks a full track")
    {
        REQUIRE(selector.confirm(
            1, scope, app::confirmed_grade(domain::MediaExtent::Preview, domain::MediaQuality::Lossless), clock.now()));
        CHECK(selector.poll(clock.now()).winner_ == 0);
    }
}

TEST_CASE("initial selection respects same-grade preference without waiting on lower ceilings",
          "[application][selection]")
{
    tone_ferry::test::VirtualClock        clock;
    const auto                            scope = test_scope();
    const std::array<app::SourceProbe, 3> probes{
        {{scope, Grade::HighFull}, {scope, Grade::HighFull}, {scope, Grade::Preview}}
    };
    app::InitialSourceSelection selector{probes, clock.now() + 100ms, domain::CancellationToken{}.observe()};
    REQUIRE(selector.confirm(1, scope, Grade::HighFull, clock.now()));
    REQUIRE_FALSE(selector.poll(clock.now()).complete_);
    REQUIRE(selector.confirm(0, scope, Grade::HighFull, clock.now()));
    CHECK(selector.poll(clock.now()).winner_ == 0);
    CHECK_FALSE(selector.confirm(2, scope, Grade::Preview, clock.now()));
}

TEST_CASE("no confirmation is not a preview or a playable fallback", "[application][selection]")
{
    tone_ferry::test::VirtualClock        clock;
    const auto                            scope = test_scope();
    const std::array<app::SourceProbe, 1> probes{{{scope, Grade::LosslessFull}}};
    app::InitialSourceSelection           selector{probes, clock.now() + 10ms, domain::CancellationToken{}.observe()};
    clock.advance_by(12ms);
    auto result = selector.poll(clock.now());
    CHECK(result.complete_);
    CHECK_FALSE(result.winner_);
}

TEST_CASE("a playable search badge never guesses completeness from quality or entitlement", "[presentation][selection]")
{
    using Badge = tone_ferry::ui::presentation::SourceBadgeView;
    Badge badge{domain::ProviderId{"A"}, "provider", "lossless", domain::SourceAvailability::Available};
    CHECK(badge.extent_ == domain::MediaExtent::Unknown);
    CHECK_FALSE(badge.shows_preview_label());
    badge.extent_ = domain::MediaExtent::Preview;
    CHECK(badge.shows_preview_label());
    badge.extent_ = domain::MediaExtent::FullTrack;
    CHECK_FALSE(badge.shows_preview_label());
}

TEST_CASE("ENTITLE-01 stale provider grants cannot enter the current selection or its projections",
          "[application][selection]")
{
    tone_ferry::test::VirtualClock clock;
    auto                           b = test_scope();
    b.account_                       = domain::AccountId{domain::Uuid::random_v4()};
    auto a                           = b;
    SECTION("different account with the same VIP label and epoch")
    {
        a.account_ = domain::AccountId{domain::Uuid::random_v4()};
    }
    SECTION("same account after reauthorization")
    {
        ++b.authEpoch_;
    }
    SECTION("service-owned account switches without exposing account IDs")
    {
        a.account_.reset();
        b.account_.reset();
        ++b.authEpoch_;
    }
    SECTION("old operation for the same account")
    {
        a.operation_ = domain::OperationId{domain::Uuid::random_v4()};
    }
    SECTION("different provider")
    {
        a.provider_ = domain::ProviderId{"other"};
    }
    const std::array<app::SourceProbe, 2> probes{
        {{b, Grade::LosslessFull}, {b, Grade::Full}}
    };
    domain::CancellationToken   lifetime;
    app::InitialSourceSelection selection{probes, clock.now() + 100ms, lifetime.observe()};
    REQUIRE(selection.confirm(1, b, Grade::Full, clock.now()));
    std::optional<Grade> cached;
    std::optional<Grade> badge;
    auto                 receive = [&](const app::ProviderReplyScope& scope, Grade grade) {
        if (!selection.confirm(0, scope, grade, clock.now()))
            return false;
        cached = grade;
        badge  = grade;
        return true;
    };
    REQUIRE_FALSE(receive(a, Grade::LosslessFull));
    CHECK_FALSE(cached);
    CHECK_FALSE(badge);
    CHECK_FALSE(selection.poll(clock.now()).complete_);
    REQUIRE(receive(b, Grade::Unplayable));
    CHECK(cached == Grade::Unplayable);
    CHECK(badge == Grade::Unplayable);
    CHECK(selection.poll(clock.now()).winner_ == 1);
    lifetime.cancel();
    CHECK_FALSE(selection.poll(clock.now()).winner_);
}

TEST_CASE("revoking the old selection also rejects a matching in-flight grant before its cutoff",
          "[application][selection]")
{
    tone_ferry::test::VirtualClock        clock;
    domain::CancellationToken             lifetime;
    const auto                            scope = test_scope();
    const std::array<app::SourceProbe, 1> probes{{{scope, Grade::LosslessFull}}};
    app::InitialSourceSelection           old{probes, clock.now() + 100ms, lifetime.observe()};
    lifetime.cancel();
    REQUIRE_FALSE(old.confirm(0, scope, Grade::LosslessFull, clock.now()));
    const auto ended = old.poll(clock.now());
    CHECK(ended.complete_);
    CHECK_FALSE(ended.winner_);
}

} /* namespace */
