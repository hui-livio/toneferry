#include "toneferry/core/domain/operation_context.hpp"

#include <algorithm>
#include <atomic>
#include <mutex>

namespace toneferry::core::domain {

struct CancellationToken::State {
    explicit State(std::shared_ptr<const State> upstream = {}) : parent(std::move(upstream)) {}

    std::atomic<bool> cancelled{false};
    // 持有不可变的父链路；父令牌销毁后，子令牌仍可查询取消状态。
    // Retain the immutable parent link so cancellation remains visible after a token is destroyed.
    const std::shared_ptr<const State> parent;
};

CancellationToken::CancellationToken() : state_(std::make_shared<State>()) {}

CancellationToken::CancellationToken(std::shared_ptr<State> state) noexcept : state_(std::move(state)) {}

void CancellationToken::cancel() const noexcept { state_->cancelled.store(true); }

bool CancellationToken::isCancelled() const noexcept {
    // 查询时向上遍历，无需向子令牌广播，也不会影响兄弟节点。
    // Walk ancestors on demand; no broadcast to children or mutation of sibling scopes is needed.
    for (const auto* state = state_.get(); state != nullptr; state = state->parent.get()) {
        if (state->cancelled.load()) {
            return true;
        }
    }
    return false;
}

CancellationToken CancellationToken::child() const { return CancellationToken{std::make_shared<State>(state_)}; }

CancellationView CancellationToken::observe() const noexcept { return CancellationView{*this}; }

struct RetryBudget::State {
    explicit State(RetryLimits limits) : available(limits) {
        // 负的初始退避额度按零处理，保证后续扣减不进入负值。
        // Clamp a negative initial allowance to zero so deductions keep the budget nonnegative.
        available.backoffRemaining = std::max(available.backoffRemaining, SteadyDuration::zero());
    }

    std::mutex  mutex;
    RetryLimits available;
};

RetryBudget::RetryBudget() : RetryBudget(RetryLimits{}) {}

RetryBudget::RetryBudget(RetryLimits limits) : state_(std::make_shared<State>(limits)) {}

RetryLimits RetryBudget::remaining() const {
    const std::lock_guard lock{state_->mutex};
    return state_->available;
}

bool RetryBudget::takeAttempt() const {
    // 在同一锁内检查与扣减，避免兄弟操作同时占用最后一次尝试。
    // Check and debit under the same lock so siblings cannot both claim the last attempt.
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
    // 拒绝负时长和超额请求，不修改预算余额。
    // Reject negative or excessive requests without changing the remaining budget.
    const std::lock_guard lock{state_->mutex};
    if (duration < SteadyDuration::zero() || duration > state_->available.backoffRemaining) {
        return false;
    }
    state_->available.backoffRemaining -= duration;
    return true;
}

OperationContext OperationContext::makeChild(OperationId childId, SteadyTimePoint requestedDeadline) const {
    // 拷贝保留上下文和共享预算，只替换子操作的身份、截止时间和取消范围。
    // Copy the scope and shared budget, then replace the child identity, deadline, and token.
    auto child              = *this;
    child.operationId       = childId;
    child.parentOperationId = operationId;
    child.deadline          = std::min(deadline, requestedDeadline);
    child.cancellation      = cancellation.child();
    return child;
}

Result<void> OperationContext::checkActive(SteadyTimePoint now) const {
    // 同时取消和到期时优先报取消；这里只做启动前检查，不推断外部执行结果。
    // Prefer cancellation over expiry; preflight does not infer the outcome of external work.
    if (cancellation.isCancelled()) {
        return std::unexpected(ServiceError{
            .code        = ErrorCode::Cancelled,
            .messageKey  = "operation.cancelled",
            .provider    = provider,
            .operation   = operationId,
            .safeDetails = {},
        });
    }
    if (now >= deadline) {
        return std::unexpected(ServiceError{
            .code        = ErrorCode::DeadlineExceeded,
            .messageKey  = "operation.deadline_exceeded",
            .provider    = provider,
            .operation   = operationId,
            .safeDetails = {},
        });
    }
    return {};
}

}  // namespace toneferry::core::domain
