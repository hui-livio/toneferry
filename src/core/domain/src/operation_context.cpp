#include "toneferry/core/domain/operation_context.hpp"

#include <algorithm>
#include <atomic>
#include <mutex>

namespace toneferry::core::domain {

struct CancellationToken::State {
    explicit State(std::shared_ptr<const State> upstream = {}) : parent(std::move(upstream)) {}

    std::atomic<bool> cancelled{false};
    const std::shared_ptr<const State> parent;
};

CancellationToken::CancellationToken() : state_(std::make_shared<State>()) {}

CancellationToken::CancellationToken(std::shared_ptr<State> state) noexcept
    : state_(std::move(state)) {}

void CancellationToken::cancel() const noexcept { state_->cancelled.store(true); }

bool CancellationToken::isCancelled() const noexcept {
    for (const auto* state = state_.get(); state != nullptr; state = state->parent.get()) {
        if (state->cancelled.load()) {
            return true;
        }
    }
    return false;
}

CancellationToken CancellationToken::child() const {
    return CancellationToken{std::make_shared<State>(state_)};
}

struct RetryBudget::State {
    explicit State(RetryLimits limits) : available(limits) {
        available.backoffRemaining = std::max(available.backoffRemaining, SteadyDuration::zero());
    }

    std::mutex mutex;
    RetryLimits available;
};

RetryBudget::RetryBudget() : RetryBudget(RetryLimits{}) {}

RetryBudget::RetryBudget(RetryLimits limits) : state_(std::make_shared<State>(limits)) {}

RetryLimits RetryBudget::remaining() const {
    const std::lock_guard lock{state_->mutex};
    return state_->available;
}

bool RetryBudget::takeAttempt() const {
    const std::lock_guard lock{state_->mutex};
    if (state_->available.attemptsRemaining == 0) {
        return false;
    }
    --state_->available.attemptsRemaining;
    return true;
}

bool RetryBudget::takeRedirect() const {
    const std::lock_guard lock{state_->mutex};
    if (state_->available.redirectsRemaining == 0) {
        return false;
    }
    --state_->available.redirectsRemaining;
    return true;
}

bool RetryBudget::takeBackoff(SteadyDuration duration) const {
    const std::lock_guard lock{state_->mutex};
    if (duration < SteadyDuration::zero() || duration > state_->available.backoffRemaining) {
        return false;
    }
    state_->available.backoffRemaining -= duration;
    return true;
}

OperationContext OperationContext::makeChild(OperationId childId,
                                             SteadyTimePoint requestedDeadline) const {
    auto child = *this;
    child.operationId = childId;
    child.parentOperationId = operationId;
    child.deadline = std::min(deadline, requestedDeadline);
    child.cancellation = cancellation.child();
    return child;
}

Result<void> OperationContext::checkActive(SteadyTimePoint now) const {
    if (cancellation.isCancelled()) {
        return std::unexpected(ServiceError{
            .code = ErrorCode::Cancelled,
            .messageKey = "operation.cancelled",
            .provider = provider,
            .operation = operationId,
            .safeDetails = {},
        });
    }
    if (now >= deadline) {
        return std::unexpected(ServiceError{
            .code = ErrorCode::DeadlineExceeded,
            .messageKey = "operation.deadline_exceeded",
            .provider = provider,
            .operation = operationId,
            .safeDetails = {},
        });
    }
    return {};
}

} // namespace toneferry::core::domain
