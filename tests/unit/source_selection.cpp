#include "toneferry/core/application/initial_source_selection.hpp"
#include "toneferry/ui/presentation/source_badge_view.hpp"
#include "virtual_clock.hpp"

#include <catch2/catch_test_macros.hpp>

#include <array>
#include <chrono>

namespace {
using namespace std::chrono_literals;
namespace app    = toneferry::core::application;
namespace domain = toneferry::core::domain;
using Grade      = app::SourceGrade;
app::ProviderReplyScope testScope() {
    return {domain::OperationId{domain::Uuid::randomV4()}, domain::ProviderId{"test"}, std::nullopt, 0};
}
TEST_CASE("initial selection waits only for improvements and seals at the probe cutoff", "[application][selection]") {
    toneferry::test::VirtualClock         clock;
    const auto                            deadline = clock.now() + 100ms;
    const auto                            scope    = testScope();
    const std::array<app::SourceProbe, 2> probes{
        {{scope, Grade::HighFull}, {scope, Grade::LosslessFull}}
    };
    app::InitialSourceSelection selector{probes, deadline, domain::CancellationToken{}.observe()};
    REQUIRE(selector.confirm(0, scope, Grade::HighFull, clock.now()));
    REQUIRE_FALSE(selector.poll(clock.now()).complete);
    SECTION("better full recording confirmed before cutoff wins") {
        clock.advanceBy(99ms);
        REQUIRE(selector.confirm(1, scope, Grade::LosslessFull, clock.now()));
        CHECK(selector.poll(clock.now()).winner == 1);
    }
    SECTION("confirmation at the cutoff cannot displace a playable result even before timer delivery") {
        clock.advanceBy(100ms);
        CHECK_FALSE(selector.confirm(1, scope, Grade::LosslessFull, clock.now()));
        CHECK(selector.poll(clock.now()).winner == 0);
    }
    SECTION("confirmed preview never outranks a full track") {
        REQUIRE(selector.confirm(
            1, scope, app::confirmedGrade(domain::MediaExtent::Preview, domain::MediaQuality::Lossless), clock.now()));
        CHECK(selector.poll(clock.now()).winner == 0);
    }
}
TEST_CASE("initial selection respects same-grade preference without waiting on lower ceilings",
          "[application][selection]") {
    toneferry::test::VirtualClock         clock;
    const auto                            scope = testScope();
    const std::array<app::SourceProbe, 3> probes{
        {{scope, Grade::HighFull}, {scope, Grade::HighFull}, {scope, Grade::Preview}}
    };
    app::InitialSourceSelection selector{probes, clock.now() + 100ms, domain::CancellationToken{}.observe()};
    REQUIRE(selector.confirm(1, scope, Grade::HighFull, clock.now()));
    REQUIRE_FALSE(selector.poll(clock.now()).complete);
    REQUIRE(selector.confirm(0, scope, Grade::HighFull, clock.now()));
    CHECK(selector.poll(clock.now()).winner == 0);
    CHECK_FALSE(selector.confirm(2, scope, Grade::Preview, clock.now()));
}
TEST_CASE("no confirmation is not a preview or a playable fallback", "[application][selection]") {
    toneferry::test::VirtualClock         clock;
    const auto                            scope = testScope();
    const std::array<app::SourceProbe, 1> probes{{{scope, Grade::LosslessFull}}};
    app::InitialSourceSelection           selector{probes, clock.now() + 10ms, domain::CancellationToken{}.observe()};
    clock.advanceBy(12ms);
    auto result = selector.poll(clock.now());
    CHECK(result.complete);
    CHECK_FALSE(result.winner);
}

TEST_CASE("a playable search badge never guesses completeness from quality or entitlement",
          "[presentation][selection]") {
    using Badge = toneferry::ui::presentation::SourceBadgeView;
    Badge badge{domain::ProviderId{"A"}, "provider", "lossless", domain::SourceAvailability::Available};
    CHECK(badge.extent == domain::MediaExtent::Unknown);
    CHECK_FALSE(badge.showsPreviewLabel());
    badge.extent = domain::MediaExtent::Preview;
    CHECK(badge.showsPreviewLabel());
    badge.extent = domain::MediaExtent::FullTrack;
    CHECK_FALSE(badge.showsPreviewLabel());
}

TEST_CASE("ENTITLE-01 stale provider grants cannot enter the current selection or its projections",
          "[application][selection]") {
    toneferry::test::VirtualClock clock;
    auto                          b = testScope();
    b.account                       = domain::AccountId{domain::Uuid::randomV4()};
    auto a                          = b;
    SECTION("different account with the same VIP label and epoch") {
        a.account = domain::AccountId{domain::Uuid::randomV4()};
    }
    SECTION("same account after reauthorization") { ++b.authEpoch; }
    SECTION("service-owned account switches without exposing account IDs") {
        a.account.reset();
        b.account.reset();
        ++b.authEpoch;
    }
    SECTION("old operation for the same account") { a.operation = domain::OperationId{domain::Uuid::randomV4()}; }
    SECTION("different provider") { a.provider = domain::ProviderId{"other"}; }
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
    CHECK_FALSE(selection.poll(clock.now()).complete);
    REQUIRE(receive(b, Grade::Unplayable));
    CHECK(cached == Grade::Unplayable);
    CHECK(badge == Grade::Unplayable);
    CHECK(selection.poll(clock.now()).winner == 1);
    lifetime.cancel();
    CHECK_FALSE(selection.poll(clock.now()).winner);
}

TEST_CASE("revoking the old selection also rejects a matching in-flight grant before its cutoff",
          "[application][selection]") {
    toneferry::test::VirtualClock         clock;
    domain::CancellationToken             lifetime;
    const auto                            scope = testScope();
    const std::array<app::SourceProbe, 1> probes{{{scope, Grade::LosslessFull}}};
    app::InitialSourceSelection           old{probes, clock.now() + 100ms, lifetime.observe()};
    lifetime.cancel();
    REQUIRE_FALSE(old.confirm(0, scope, Grade::LosslessFull, clock.now()));
    const auto ended = old.poll(clock.now());
    CHECK(ended.complete);
    CHECK_FALSE(ended.winner);
}

} /* namespace */
