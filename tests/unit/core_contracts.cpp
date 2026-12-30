#include <catch2/catch_test_macros.hpp>

import std;
import ToneFerry.Core.Domain;
import ToneFerry.Test.VirtualClock;

namespace
{

using namespace tone_ferry::core::domain;
using namespace std::chrono_literals;

static_assert(!std::is_same_v<TrackId, SourceId>);
static_assert(!std::is_convertible_v<SourceId, TrackId>);
static_assert(!std::is_convertible_v<Uuid, TrackId>);
static_assert(!std::is_convertible_v<PluginId, ProviderId>);
static_assert(!std::is_default_constructible_v<OperationId>);
static_assert(!std::is_same_v<SteadyTimePoint, UtcTimePoint>);

TEST_CASE("virtual clock advances across threads without affecting other fixtures", "[core][clock]")
{
    tone_ferry::test::VirtualClock clock;
    tone_ferry::test::VirtualClock other;
    clock.advance_by(1s);
    SteadyTimePoint observed;
    std::jthread    worker{[&] {
        observed = clock.now();
        clock.advance_by(2s);
    }};
    worker.join();
    CHECK(observed == SteadyTimePoint{} + 1s);
    CHECK(clock.now() == SteadyTimePoint{} + 3s);
    CHECK(other.now() == SteadyTimePoint{});
    CHECK_THROWS_AS(clock.advance_to(observed), std::invalid_argument);
    CHECK_THROWS_AS(clock.advance_by(-1ms), std::invalid_argument);
    CHECK(clock.now() == SteadyTimePoint{} + 3s);
    clock.advance_to(SteadyTimePoint::max());
    CHECK_THROWS_AS(clock.advance_by(1ms), std::overflow_error);
    CHECK(clock.now() == SteadyTimePoint::max());
}

TEST_CASE("core.contracts.identity", "[core][uuid]")
{
    const auto parsed = Uuid::parse("00112233-4455-6677-8899-AABBCCDDEEFF");
    REQUIRE(parsed.has_value());
    constexpr Uuid::Bytes kExpectedBytes{
        0x00, 0x11, 0x22, 0x33, 0x44, 0x55, 0x66, 0x77, 0x88, 0x99, 0xaa, 0xbb, 0xcc, 0xdd, 0xee, 0xff,
    };
    REQUIRE(parsed->bytes() == kExpectedBytes);
    REQUIRE(Uuid{kExpectedBytes}.to_string() == "00112233-4455-6677-8899-aabbccddeeff");
    REQUIRE(Uuid::parse(parsed->to_string()) == parsed);
    REQUIRE(!Uuid::parse("00112233-4455-6677-8899-aabbccddeef"));
    REQUIRE(!Uuid::parse("00112233_4455-6677-8899-aabbccddeeff"));
    REQUIRE(!Uuid::parse("!0112233-4455-6677-8899-aabbccddeeff"));

    // 截取一个末尾没有 NUL 的视图，验证解析遵循视图边界。
    // Parse a bounded view with no terminating NUL at its boundary.
    constexpr std::string_view kWrapped = "[00112233-4455-6677-8899-aabbccddeeff]";
    REQUIRE(Uuid::parse(kWrapped.substr(1, kWrapped.size() - 2)) == parsed);

    const auto checkGenerated = [](const Uuid& generated, char expectedVersion) {
        constexpr std::size_t kVersionPosition = 14;
        constexpr std::size_t kVariantPosition = 19;
        const auto            serialized       = generated.to_string();
        REQUIRE(serialized[kVersionPosition] == expectedVersion);
        REQUIRE(std::string_view{"89ab"}.contains(serialized[kVariantPosition]));
        REQUIRE(Uuid::parse(serialized) == generated);
    };
    checkGenerated(Uuid::random_v4(), '4');

    using std::chrono::milliseconds;
    using std::chrono::system_clock;
    const auto before   = std::chrono::floor<milliseconds>(system_clock::now()).time_since_epoch();
    const auto timeUuid = Uuid::time_v7();
    const auto after    = std::chrono::floor<milliseconds>(system_clock::now()).time_since_epoch();
    checkGenerated(timeUuid, '7');

    // UUID v7 的首 48 位按大端序存储 Unix 毫秒时间戳。
    // UUID v7 stores Unix milliseconds in the first 48 bits, most significant byte first.
    constexpr std::size_t  kTimestampBytes = 6;
    constexpr unsigned int kBitsPerByte    = 8;
    const auto             bytes           = timeUuid.bytes();
    std::uint64_t          unixMillis      = 0;
    for (std::size_t index = 0; index < kTimestampBytes; ++index)
    {
        unixMillis = (unixMillis << kBitsPerByte) | std::uint64_t{bytes[index]};
    }
    constexpr auto kClockPrecision = 1ms;
    const auto     timestamp       = milliseconds{static_cast<milliseconds::rep>(unixMillis)};
    REQUIRE((timestamp >= std::min(before, after) - kClockPrecision &&
             timestamp <= std::max(before, after) + kClockPrecision));
    REQUIRE(TrackId{*parsed}.value() == *parsed);
    REQUIRE(ExternalTrackKey{ProviderId{"one"}, "42"} != ExternalTrackKey{ProviderId{"two"}, "42"});
}

TEST_CASE("UUID generation is safe across worker threads after startup", "[core][uuid]")
{
    REQUIRE(Uuid::initialize_generation());
    std::array<std::future<std::vector<std::string>>, 4> workers;
    for (auto& worker : workers)
    {
        worker = std::async(std::launch::async, [] {
            std::vector<std::string> ids;
            for (int i{}; i < 64; ++i)
            {
                ids.push_back(Uuid::random_v4().to_string());
                ids.push_back(Uuid::time_v7().to_string());
            }
            return ids;
        });
    }
    std::set<std::string> unique;
    for (auto& worker : workers)
    {
        for (const auto& id : worker.get())
        {
            REQUIRE(Uuid::parse(id).has_value());
            REQUIRE(unique.insert(id).second);
        }
    }
    CHECK(unique.size() == 512);
}

TEST_CASE("core.contracts.result", "[core][result]")
{
    constexpr int kExpectedValue = 42;
    auto          data           = Result<std::unique_ptr<int>>{std::make_unique<int>(kExpectedValue)};
    REQUIRE((data.has_value() && **data == kExpectedValue));

    const Result<int> failure = std::unexpected(ServiceError{
        .code_               = ErrorCode::OutcomeUnknown,
        .messageKey_         = "operation.outcome_unknown",
        .userActionRequired_ = true,
        .safeDetails_        = {},
    });
    REQUIRE((!failure && failure.error().code_ == ErrorCode::OutcomeUnknown && failure.error().userActionRequired_ &&
             !failure.error().retryable_));
}

TEST_CASE("core.contracts.cancellation", "[core][cancellation]")
{
    const CancellationToken root;
    const auto              first      = root.child();
    const auto              sibling    = root.child();
    const auto              grandchild = first.child();
    const auto              leaf       = root.child().child();
    first.cancel();
    REQUIRE((first.is_cancelled() && grandchild.is_cancelled()));
    REQUIRE((!root.is_cancelled() && !sibling.is_cancelled()));

    std::jthread cancelRoot{[copied = root] {
        copied.cancel();
        copied.cancel();
    }};
    cancelRoot.join();
    REQUIRE((root.is_cancelled() && sibling.is_cancelled()));
    REQUIRE(leaf.is_cancelled());
    REQUIRE(root.child().is_cancelled());
}

TEST_CASE("core.contracts.operation_context", "[core][operation]")
{
    const auto parentId            = OperationId{Uuid{Uuid::Bytes{}}};
    auto       childBytes          = Uuid::Bytes{};
    childBytes.front()             = 1;
    const auto             childId = OperationId{Uuid{childBytes}};
    const auto             start   = SteadyTimePoint{};
    const OperationContext parent{
        .operationId_        = parentId,
        .playbackSessionId_  = PlaybackSessionId{Uuid{Uuid::Bytes{}}},
        .playbackGeneration_ = 7,
        .deadline_           = start + 2s,
        .cancellation_       = {},
        .retryBudget_        = RetryBudget{{2, 1, 50ms}},
        .provider_           = ProviderId{"local"},
        .account_            = AccountId{Uuid{Uuid::Bytes{}}},
        .authEpoch_          = 3,
    };
    const auto child = parent.make_child(childId, start + 5s);
    REQUIRE((child.operationId_ == childId && child.parentOperationId_ == parentId));
    REQUIRE(child.deadline_ == parent.deadline_);
    REQUIRE(parent.make_child(childId, start + 1s).deadline_ == start + 1s);
    REQUIRE((child.playbackSessionId_ == parent.playbackSessionId_ &&
             child.playbackGeneration_ == parent.playbackGeneration_ && child.provider_ == parent.provider_ &&
             child.account_ == parent.account_ && child.authEpoch_ == parent.authEpoch_));

    REQUIRE((child.retryBudget_.take_attempt() && parent.retryBudget_.take_attempt() &&
             !child.retryBudget_.take_attempt()));
    REQUIRE((parent.retryBudget_.take_redirect() && !child.retryBudget_.take_redirect()));
    REQUIRE((!child.retryBudget_.take_backoff(-1ms) && !child.retryBudget_.take_backoff(51ms) &&
             parent.retryBudget_.remaining().backoffRemaining_ == 50ms));
    REQUIRE((child.retryBudget_.take_backoff(50ms) && !parent.retryBudget_.take_backoff(1ms)));
    REQUIRE(child.check_active(start).has_value());

    const auto expired = child.check_active(parent.deadline_);
    REQUIRE((!expired && expired.error().code_ == ErrorCode::DeadlineExceeded &&
             expired.error().messageKey_ == "operation.deadline_exceeded" && expired.error().operation_ == childId &&
             expired.error().provider_ == parent.provider_));
    parent.cancellation_.cancel();
    const auto cancelled = child.check_active(start);
    REQUIRE((!cancelled && cancelled.error().code_ == ErrorCode::Cancelled &&
             cancelled.error().messageKey_ == "operation.cancelled" && cancelled.error().operation_ == childId));
}

TEST_CASE("core.contracts.concurrent_budget", "[core][retry]")
{
    constexpr std::uint32_t     kAttempts = 127;
    const RetryBudget           budget{RetryLimits{.attemptsRemaining_ = kAttempts}};
    std::atomic<std::uint32_t>  consumed{0};
    std::array<std::jthread, 4> workers;
    for (auto& worker : workers)
    {
        worker = std::jthread{[budget, &consumed] {
            while (budget.take_attempt())
            {
                ++consumed;
            }
        }};
    }
    for (auto& worker : workers)
    {
        worker.join();
    }
    REQUIRE((consumed.load() == kAttempts && budget.remaining().attemptsRemaining_ == 0));
}

}  // namespace
