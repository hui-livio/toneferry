module ToneFerry.Core.Domain;

import std;

namespace tone_ferry::core::domain
{

struct CancellationToken::State
{
    explicit State(std::shared_ptr<const State> upstream = {}) : parent_(std::move(upstream))
    {
    }

    std::atomic<bool> cancelled_{false};
    /* 持有不可变的父链路；父令牌销毁后，子令牌仍可查询取消状态。
     * Retain the immutable parent link so cancellation remains visible after a token is destroyed. */
    const std::shared_ptr<const State> parent_;
};

CancellationToken::CancellationToken() : state_(std::make_shared<State>())
{
}

CancellationToken::CancellationToken(std::shared_ptr<State> state) noexcept : state_(std::move(state))
{
}

void CancellationToken::cancel() const noexcept
{
    state_->cancelled_.store(true);
}

bool CancellationToken::is_cancelled() const noexcept
{
    /* 查询时向上遍历，无需向子令牌广播，也不会影响兄弟节点。
     * Walk ancestors on demand; no broadcast to children or mutation of sibling scopes is needed. */
    for (const auto* state = state_.get(); state != nullptr; state = state->parent_.get())
    {
        if (state->cancelled_.load())
        {
            return true;
        }
    }
    return false;
}

CancellationToken CancellationToken::child() const
{
    return CancellationToken{std::make_shared<State>(state_)};
}

CancellationView CancellationToken::observe() const noexcept
{
    return CancellationView{*this};
}

struct RetryBudget::State
{
    explicit State(RetryLimits limits) : available_(limits)
    {
        /* 负的初始退避额度按零处理，保证后续扣减不进入负值。
         * Clamp a negative initial allowance to zero so deductions keep the budget nonnegative. */
        available_.backoffRemaining_ = std::max(available_.backoffRemaining_, SteadyDuration::zero());
    }

    std::mutex  mutex_;
    RetryLimits available_;
};

RetryBudget::RetryBudget() : RetryBudget(RetryLimits{})
{
}

RetryBudget::RetryBudget(RetryLimits limits) : state_(std::make_shared<State>(limits))
{
}

RetryLimits RetryBudget::remaining() const
{
    const std::lock_guard lock{state_->mutex_};
    return state_->available_;
}

bool RetryBudget::take_attempt() const
{
    /* 在同一锁内检查与扣减，避免兄弟操作同时占用最后一次尝试。
     * Check and debit under the same lock so siblings cannot both claim the last attempt. */
    const std::lock_guard lock{state_->mutex_};
    if (state_->available_.attemptsRemaining_ == 0)
    {
        return false;
    }
    --state_->available_.attemptsRemaining_;
    return true;
}

bool RetryBudget::take_redirect() const
{
    const std::lock_guard lock{state_->mutex_};
    if (state_->available_.redirectsRemaining_ == 0)
    {
        return false;
    }
    --state_->available_.redirectsRemaining_;
    return true;
}

bool RetryBudget::take_backoff(SteadyDuration duration) const
{
    /* 拒绝负时长和超额请求，不修改预算余额。
     * Reject negative or excessive requests without changing the remaining budget. */
    const std::lock_guard lock{state_->mutex_};
    if (duration < SteadyDuration::zero() || duration > state_->available_.backoffRemaining_)
    {
        return false;
    }
    state_->available_.backoffRemaining_ -= duration;
    return true;
}

OperationContext OperationContext::make_child(OperationId childId, SteadyTimePoint requestedDeadline) const
{
    /* 拷贝保留上下文和共享预算，只替换子操作的身份、截止时间和取消范围。
     * Copy the scope and shared budget, then replace the child identity, deadline, and token. */
    auto child               = *this;
    child.operationId_       = childId;
    child.parentOperationId_ = operationId_;
    child.deadline_          = std::min(deadline_, requestedDeadline);
    child.cancellation_      = cancellation_.child();
    return child;
}

Result<void> OperationContext::check_active(SteadyTimePoint now) const
{
    /* 同时取消和到期时优先报取消；这里只做启动前检查，不推断外部执行结果。
     * Prefer cancellation over expiry; preflight does not infer the outcome of external work. */
    if (cancellation_.is_cancelled())
    {
        return std::unexpected(ServiceError{
            .code_        = ErrorCode::Cancelled,
            .messageKey_  = "operation.cancelled",
            .provider_    = provider_,
            .operation_   = operationId_,
            .safeDetails_ = {},
        });
    }
    if (now >= deadline_)
    {
        return std::unexpected(ServiceError{
            .code_        = ErrorCode::DeadlineExceeded,
            .messageKey_  = "operation.deadline_exceeded",
            .provider_    = provider_,
            .operation_   = operationId_,
            .safeDetails_ = {},
        });
    }
    return {};
}

} /* namespace tone_ferry::core::domain */
