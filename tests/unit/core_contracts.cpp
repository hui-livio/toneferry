#include "toneferry/core/domain/operation_context.hpp"

#include <algorithm>
#include <array>
#include <atomic>
#include <chrono>
#include <cstdint>
#include <cstdlib>
#include <iostream>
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

void require(bool condition, std::string_view description) {
    if (!condition) {
        std::cerr << description << '\n';
        std::exit(EXIT_FAILURE);
    }
}

void testIdentity() {
    const auto parsed = Uuid::parse("00112233-4455-6677-8899-AABBCCDDEEFF");
    if (!parsed) {
        std::cerr << "UUID parser rejected uppercase hex\n";
        std::exit(EXIT_FAILURE);
    }
    constexpr Uuid::Bytes expectedBytes{
        0x00, 0x11, 0x22, 0x33, 0x44, 0x55, 0x66, 0x77,
        0x88, 0x99, 0xaa, 0xbb, 0xcc, 0xdd, 0xee, 0xff,
    };
    require(parsed->bytes() == expectedBytes, "UUID parser did not preserve wire byte order");
    require(Uuid{expectedBytes}.toString() == "00112233-4455-6677-8899-aabbccddeeff",
            "UUID did not serialize in canonical form");
    require(Uuid::parse(parsed->toString()) == parsed, "UUID round trip changed bytes");
    require(!Uuid::parse("00112233-4455-6677-8899-aabbccddeef"), "UUID accepted a short input");
    require(!Uuid::parse("00112233_4455-6677-8899-aabbccddeeff"),
            "UUID accepted a wrong separator");
    require(!Uuid::parse("!0112233-4455-6677-8899-aabbccddeeff"), "UUID accepted non-hex input");

    // Parse a bounded view with no terminating NUL at the view boundary.
    constexpr std::string_view wrapped = "[00112233-4455-6677-8899-aabbccddeeff]";
    require(Uuid::parse(wrapped.substr(1, wrapped.size() - 2)) == parsed,
            "UUID parser did not respect the string_view boundary");

    const auto checkGenerated = [](const Uuid& generated, char expectedVersion) {
        constexpr std::size_t versionPosition = 14;
        constexpr std::size_t variantPosition = 19;
        const auto serialized = generated.toString();
        require(serialized[versionPosition] == expectedVersion, "Generated UUID has wrong version");
        require(std::string_view{"89ab"}.contains(serialized[variantPosition]),
                "Generated UUID uses a wrong variant");
        require(Uuid::parse(serialized) == generated, "Generated UUID did not round trip");
    };
    checkGenerated(Uuid::randomV4(), '4');

    using std::chrono::milliseconds;
    using std::chrono::system_clock;
    const auto before = std::chrono::floor<milliseconds>(system_clock::now()).time_since_epoch();
    const auto timeUuid = Uuid::timeV7();
    const auto after = std::chrono::floor<milliseconds>(system_clock::now()).time_since_epoch();
    checkGenerated(timeUuid, '7');

    // UUID v7 stores Unix milliseconds in the first 48 bits, most significant byte first.
    constexpr std::size_t timestampBytes = 6;
    constexpr unsigned int bitsPerByte = 8;
    const auto bytes = timeUuid.bytes();
    std::uint64_t unixMillis = 0;
    for (std::size_t index = 0; index < timestampBytes; ++index) {
        unixMillis = (unixMillis << bitsPerByte) | std::uint64_t{bytes[index]};
    }
    constexpr auto clockPrecision = 1ms;
    const auto timestamp = milliseconds{static_cast<milliseconds::rep>(unixMillis)};
    require(timestamp >= std::min(before, after) - clockPrecision &&
                timestamp <= std::max(before, after) + clockPrecision,
            "UUID v7 did not encode the current Unix time in milliseconds");
    require(TrackId{*parsed}.value() == *parsed, "Strong ID did not preserve the UUID");
    require(ExternalTrackKey{ProviderId{"one"}, "42"} != ExternalTrackKey{ProviderId{"two"}, "42"},
            "External track identity ignored the provider");
}

void testResult() {
    constexpr int expectedValue = 42;
    auto data = Result<std::unique_ptr<int>>{std::make_unique<int>(expectedValue)};
    require(data.has_value() && **data == expectedValue, "Result lost a move-only success value");

    const Result<int> failure = std::unexpected(ServiceError{
        .code = ErrorCode::OutcomeUnknown,
        .messageKey = "operation.outcome_unknown",
        .userActionRequired = true,
        .safeDetails = {},
    });
    require(!failure && failure.error().code == ErrorCode::OutcomeUnknown &&
                failure.error().userActionRequired && !failure.error().retryable,
            "Result lost structured error fields");
}

void testCancellation() {
    const CancellationToken root;
    const auto first = root.child();
    const auto sibling = root.child();
    const auto grandchild = first.child();
    const auto leaf = root.child().child();
    first.cancel();
    require(first.isCancelled() && grandchild.isCancelled(),
            "Child cancellation did not propagate");
    require(!root.isCancelled() && !sibling.isCancelled(), "Cancellation went upward or sideways");

    std::jthread cancelRoot{[copied = root] {
        copied.cancel();
        copied.cancel();
    }};
    cancelRoot.join();
    require(root.isCancelled() && sibling.isCancelled(), "Shared cancellation did not propagate");
    require(leaf.isCancelled(), "Cancellation lost ancestry when an intermediate token expired");
    require(root.child().isCancelled(), "A late child ignored an already cancelled parent");
}

void testOperationContext() {
    const auto parentId = OperationId{Uuid{Uuid::Bytes{}}};
    auto childBytes = Uuid::Bytes{};
    childBytes.front() = 1;
    const auto childId = OperationId{Uuid{childBytes}};
    const auto start = SteadyTimePoint{};
    const OperationContext parent{
        .operationId = parentId,
        .playbackSessionId = PlaybackSessionId{Uuid{Uuid::Bytes{}}},
        .playbackGeneration = 7,
        .deadline = start + 2s,
        .cancellation = {},
        .retryBudget = RetryBudget{{2, 1, 50ms}},
        .provider = ProviderId{"local"},
        .account = AccountId{Uuid{Uuid::Bytes{}}},
        .authEpoch = 3,
    };
    const auto child = parent.makeChild(childId, start + 5s);
    require(child.operationId == childId && child.parentOperationId == parentId,
            "Child operation IDs are not correlated");
    require(child.deadline == parent.deadline, "Child extended the parent's deadline");
    require(parent.makeChild(childId, start + 1s).deadline == start + 1s,
            "Child ignored its earlier deadline");
    require(child.playbackSessionId == parent.playbackSessionId &&
                child.playbackGeneration == parent.playbackGeneration &&
                child.provider == parent.provider && child.account == parent.account &&
                child.authEpoch == parent.authEpoch,
            "Child lost playback or account scope");

    require(child.retryBudget.takeAttempt() && parent.retryBudget.takeAttempt() &&
                !child.retryBudget.takeAttempt(),
            "Child reset the shared attempt budget");
    require(parent.retryBudget.takeRedirect() && !child.retryBudget.takeRedirect(),
            "Child reset the shared redirect budget");
    require(!child.retryBudget.takeBackoff(-1ms) && !child.retryBudget.takeBackoff(51ms) &&
                parent.retryBudget.remaining().backoffRemaining == 50ms,
            "Invalid backoff changed the shared budget");
    require(child.retryBudget.takeBackoff(50ms) && !parent.retryBudget.takeBackoff(1ms),
            "Child did not share the backoff budget");
    require(child.checkActive(start).has_value(), "Preflight rejected active work");

    const auto expired = child.checkActive(parent.deadline);
    require(!expired && expired.error().code == ErrorCode::DeadlineExceeded &&
                expired.error().messageKey == "operation.deadline_exceeded" &&
                expired.error().operation == childId && expired.error().provider == parent.provider,
            "Deadline boundary did not produce a correlated error");
    parent.cancellation.cancel();
    const auto cancelled = child.checkActive(start);
    require(!cancelled && cancelled.error().code == ErrorCode::Cancelled &&
                cancelled.error().messageKey == "operation.cancelled" &&
                cancelled.error().operation == childId,
            "Child preflight did not observe parent cancellation");
}

void testConcurrentBudget() {
    constexpr std::uint32_t attempts = 127;
    const RetryBudget budget{{attempts, 0, 0ms}};
    std::atomic<std::uint32_t> consumed{0};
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
    require(consumed.load() == attempts && budget.remaining().attemptsRemaining == 0,
            "Concurrent copies over- or under-consumed the shared retry budget");
}

} // namespace

int main() {
    testIdentity();
    testResult();
    testCancellation();
    testOperationContext();
    testConcurrentBudget();
}
