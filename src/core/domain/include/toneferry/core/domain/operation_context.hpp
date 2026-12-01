#ifndef TONEFERRY_CORE_DOMAIN_OPERATION_CONTEXT_HPP
#define TONEFERRY_CORE_DOMAIN_OPERATION_CONTEXT_HPP

#include "toneferry/core/domain/service_error.hpp"

#include <chrono>
#include <memory>

namespace toneferry::core::domain {

using SteadyTimePoint = std::chrono::steady_clock::time_point;
using SteadyDuration = std::chrono::steady_clock::duration;
using UtcTimePoint = std::chrono::system_clock::time_point;

// Copies observe the same cancellation state; children also observe all ancestors.
class CancellationToken {
  public:
    CancellationToken();
    CancellationToken(const CancellationToken&) noexcept = default;
    CancellationToken& operator=(const CancellationToken&) noexcept = default;

    void cancel() const noexcept;
    [[nodiscard]] bool isCancelled() const noexcept;
    [[nodiscard]] CancellationToken child() const;

  private:
    struct State;
    explicit CancellationToken(std::shared_ptr<State> state) noexcept;

    std::shared_ptr<State> state_;
};

struct RetryLimits {
    std::uint32_t attemptsRemaining = 0;
    std::uint32_t redirectsRemaining = 0;
    SteadyDuration backoffRemaining{};
};

// Copies share one synchronized budget. A snapshot does not reserve budget.
class RetryBudget {
  public:
    RetryBudget();
    explicit RetryBudget(RetryLimits limits);
    RetryBudget(const RetryBudget&) noexcept = default;
    RetryBudget& operator=(const RetryBudget&) noexcept = default;

    [[nodiscard]] RetryLimits remaining() const;
    [[nodiscard]] bool takeAttempt() const;
    [[nodiscard]] bool takeRedirect() const;
    [[nodiscard]] bool takeBackoff(SteadyDuration duration) const;

  private:
    struct State;
    std::shared_ptr<State> state_;
};

struct OperationContext {
    OperationId operationId;
    std::optional<OperationId> parentOperationId = std::nullopt;
    std::optional<PlaybackSessionId> playbackSessionId = std::nullopt;
    std::optional<PlaybackGeneration> playbackGeneration = std::nullopt;
    SteadyTimePoint deadline = SteadyTimePoint::min();
    CancellationToken cancellation;
    RetryBudget retryBudget;
    std::optional<ProviderId> provider = std::nullopt;
    std::optional<AccountId> account = std::nullopt;
    std::uint64_t authEpoch = 0;

    [[nodiscard]] OperationContext makeChild(OperationId childId,
                                             SteadyTimePoint requestedDeadline) const;

    // Preflight for new work, not a terminal verdict on an external side effect.
    [[nodiscard]] Result<void> checkActive(SteadyTimePoint now) const;
};

} // namespace toneferry::core::domain

#endif // TONEFERRY_CORE_DOMAIN_OPERATION_CONTEXT_HPP
