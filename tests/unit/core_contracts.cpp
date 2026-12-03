#include "toneferry/core/domain/operation_context.hpp"
#include "virtual_clock.hpp"

#include <catch2/catch_test_macros.hpp>

#include <algorithm>
#include <array>
#include <atomic>
#include <chrono>
#include <cstdint>
#include <memory>
#include <string_view>
#include <thread>
#include <type_traits>

namespace {

using namespace toneferry::core::domain;
using namespace std::chrono_literals;

static_assert(!std::is_same_v<TrackId, SourceId>);
static_assert(!std::is_convertible_v<SourceId, TrackId>);
static_assert(!std::is_convertible_v<Uuid, TrackId>);
static_assert(!std::is_convertible_v<PluginId, ProviderId>);
static_assert(!std::is_default_constructible_v<OperationId>);
static_assert(!std::is_same_v<SteadyTimePoint, UtcTimePoint>);

TEST_CASE("virtual clock advances across threads without affecting other fixtures", "[core][clock]") {
    toneferry::test::VirtualClock clock;
    toneferry::test::VirtualClock other;
    clock.advanceBy(1s);
    SteadyTimePoint observed;
    std::jthread    worker{[&] {
        observed = clock.now();
        clock.advanceBy(2s);
    }};
    worker.join();
    CHECK(observed == SteadyTimePoint{} + 1s);
    CHECK(clock.now() == SteadyTimePoint{} + 3s);
    CHECK(other.now() == SteadyTimePoint{});
    CHECK_THROWS_AS(clock.advanceTo(observed), std::invalid_argument);
    CHECK_THROWS_AS(clock.advanceBy(-1ms), std::invalid_argument);
    CHECK(clock.now() == SteadyTimePoint{} + 3s);
    clock.advanceTo(SteadyTimePoint::max());
    CHECK_THROWS_AS(clock.advanceBy(1ms), std::overflow_error);
    CHECK(clock.now() == SteadyTimePoint::max());
}

TEST_CASE("core.contracts.identity", "[core][uuid]") {
    const auto parsed = Uuid::parse("00112233-4455-6677-8899-AABBCCDDEEFF");
    REQUIRE(parsed.has_value());
    constexpr Uuid::Bytes expectedBytes{
        0x00, 0x11, 0x22, 0x33, 0x44, 0x55, 0x66, 0x77, 0x88, 0x99, 0xaa, 0xbb, 0xcc, 0xdd, 0xee, 0xff,
    };
    REQUIRE(parsed->bytes() == expectedBytes);
    REQUIRE(Uuid{expectedBytes}.toString() == "00112233-4455-6677-8899-aabbccddeeff");
    REQUIRE(Uuid::parse(parsed->toString()) == parsed);
    REQUIRE(!Uuid::parse("00112233-4455-6677-8899-aabbccddeef"));
    REQUIRE(!Uuid::parse("00112233_4455-6677-8899-aabbccddeeff"));
    REQUIRE(!Uuid::parse("!0112233-4455-6677-8899-aabbccddeeff"));

    // 截取一个末尾没有 NUL 的视图，验证解析遵循视图边界。
    // Parse a bounded view with no terminating NUL at its boundary.
    constexpr std::string_view wrapped = "[00112233-4455-6677-8899-aabbccddeeff]";
    REQUIRE(Uuid::parse(wrapped.substr(1, wrapped.size() - 2)) == parsed);

    const auto checkGenerated = [](const Uuid& generated, char expectedVersion) {
        constexpr std::size_t versionPosition = 14;
        constexpr std::size_t variantPosition = 19;
        const auto            serialized      = generated.toString();
        REQUIRE(serialized[versionPosition] == expectedVersion);
        REQUIRE(std::string_view{"89ab"}.contains(serialized[variantPosition]));
        REQUIRE(Uuid::parse(serialized) == generated);
    };
    checkGenerated(Uuid::randomV4(), '4');

    using std::chrono::milliseconds;
    using std::chrono::system_clock;
    const auto before   = std::chrono::floor<milliseconds>(system_clock::now()).time_since_epoch();
    const auto timeUuid = Uuid::timeV7();
    const auto after    = std::chrono::floor<milliseconds>(system_clock::now()).time_since_epoch();
    checkGenerated(timeUuid, '7');

    // UUID v7 的首 48 位按大端序存储 Unix 毫秒时间戳。
    // UUID v7 stores Unix milliseconds in the first 48 bits, most significant byte first.
    constexpr std::size_t  timestampBytes = 6;
    constexpr unsigned int bitsPerByte    = 8;
    const auto             bytes          = timeUuid.bytes();
    std::uint64_t          unixMillis     = 0;
    for (std::size_t index = 0; index < timestampBytes; ++index) {
        unixMillis = (unixMillis << bitsPerByte) | std::uint64_t{bytes[index]};
    }
    constexpr auto clockPrecision = 1ms;
    const auto     timestamp      = milliseconds{static_cast<milliseconds::rep>(unixMillis)};
    REQUIRE((timestamp >= std::min(before, after) - clockPrecision &&
             timestamp <= std::max(before, after) + clockPrecision));
    REQUIRE(TrackId{*parsed}.value() == *parsed);
    REQUIRE(ExternalTrackKey{ProviderId{"one"}, "42"} != ExternalTrackKey{ProviderId{"two"}, "42"});
}

TEST_CASE("core.contracts.result", "[core][result]") {
    constexpr int expectedValue = 42;
    auto          data          = Result<std::unique_ptr<int>>{std::make_unique<int>(expectedValue)};
    REQUIRE((data.has_value() && **data == expectedValue));

    const Result<int> failure = std::unexpected(ServiceError{
        .code               = ErrorCode::OutcomeUnknown,
        .messageKey         = "operation.outcome_unknown",
        .userActionRequired = true,
        .safeDetails        = {},
    });
    REQUIRE((!failure && failure.error().code == ErrorCode::OutcomeUnknown && failure.error().userActionRequired &&
             !failure.error().retryable));
}

TEST_CASE("core.contracts.cancellation", "[core][cancellation]") {
    const CancellationToken root;
    const auto              first      = root.child();
    const auto              sibling    = root.child();
    const auto              grandchild = first.child();
    const auto              leaf       = root.child().child();
    first.cancel();
    REQUIRE((first.isCancelled() && grandchild.isCancelled()));
    REQUIRE((!root.isCancelled() && !sibling.isCancelled()));

    std::jthread cancelRoot{[copied = root] {
        copied.cancel();
        copied.cancel();
    }};
    cancelRoot.join();
    REQUIRE((root.isCancelled() && sibling.isCancelled()));
    REQUIRE(leaf.isCancelled());
    REQUIRE(root.child().isCancelled());
}

TEST_CASE("core.contracts.operation_context", "[core][operation]") {
    const auto parentId            = OperationId{Uuid{Uuid::Bytes{}}};
    auto       childBytes          = Uuid::Bytes{};
    childBytes.front()             = 1;
    const auto             childId = OperationId{Uuid{childBytes}};
    const auto             start   = SteadyTimePoint{};
    const OperationContext parent{
        .operationId        = parentId,
        .playbackSessionId  = PlaybackSessionId{Uuid{Uuid::Bytes{}}},
        .playbackGeneration = 7,
        .deadline           = start + 2s,
        .cancellation       = {},
        .retryBudget        = RetryBudget{{2, 1, 50ms}},
        .provider           = ProviderId{"local"},
        .account            = AccountId{Uuid{Uuid::Bytes{}}},
        .authEpoch          = 3,
    };
    const auto child = parent.makeChild(childId, start + 5s);
    REQUIRE((child.operationId == childId && child.parentOperationId == parentId));
    REQUIRE(child.deadline == parent.deadline);
    REQUIRE(parent.makeChild(childId, start + 1s).deadline == start + 1s);
    REQUIRE((child.playbackSessionId == parent.playbackSessionId &&
             child.playbackGeneration == parent.playbackGeneration && child.provider == parent.provider &&
             child.account == parent.account && child.authEpoch == parent.authEpoch));

    REQUIRE((child.retryBudget.takeAttempt() && parent.retryBudget.takeAttempt() && !child.retryBudget.takeAttempt()));
    REQUIRE((parent.retryBudget.takeRedirect() && !child.retryBudget.takeRedirect()));
    REQUIRE((!child.retryBudget.takeBackoff(-1ms) && !child.retryBudget.takeBackoff(51ms) &&
             parent.retryBudget.remaining().backoffRemaining == 50ms));
    REQUIRE((child.retryBudget.takeBackoff(50ms) && !parent.retryBudget.takeBackoff(1ms)));
    REQUIRE(child.checkActive(start).has_value());

    const auto expired = child.checkActive(parent.deadline);
    REQUIRE((!expired && expired.error().code == ErrorCode::DeadlineExceeded &&
             expired.error().messageKey == "operation.deadline_exceeded" && expired.error().operation == childId &&
             expired.error().provider == parent.provider));
    parent.cancellation.cancel();
    const auto cancelled = child.checkActive(start);
    REQUIRE((!cancelled && cancelled.error().code == ErrorCode::Cancelled &&
             cancelled.error().messageKey == "operation.cancelled" && cancelled.error().operation == childId));
}

TEST_CASE("core.contracts.concurrent_budget", "[core][retry]") {
    constexpr std::uint32_t     attempts = 127;
    const RetryBudget           budget{RetryLimits{.attemptsRemaining = attempts}};
    std::atomic<std::uint32_t>  consumed{0};
    std::array<std::jthread, 4> workers;
    for (auto& worker : workers) {
        worker = std::jthread{[budget, &consumed] {
            while (budget.takeAttempt()) {
                ++consumed;
            }
        }};
    }
    for (auto& worker : workers) {
        worker.join();
    }
    REQUIRE((consumed.load() == attempts && budget.remaining().attemptsRemaining == 0));
}

}  // namespace
