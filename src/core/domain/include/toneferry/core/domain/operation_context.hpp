#pragma once

#include "toneferry/core/domain/service_error.hpp"

#include <chrono>
#include <memory>

namespace toneferry::core::domain {

// deadline 和时长使用单调时钟；对外时间戳使用系统时钟。
// Use a monotonic clock for deadlines and elapsed time, and the system clock for timestamps.
using SteadyTimePoint = std::chrono::steady_clock::time_point;
using SteadyDuration  = std::chrono::steady_clock::duration;
using UtcTimePoint    = std::chrono::system_clock::time_point;

class CancellationView;

/// 取消令牌的副本共享状态，子令牌还会查询所有祖先的状态。
/// Token copies share state; a child also observes cancellation of any ancestor.
class CancellationToken {
public:
    CancellationToken();
    CancellationToken(const CancellationToken&) noexcept            = default;
    CancellationToken& operator=(const CancellationToken&) noexcept = default;

    /// 幂等地标记取消；唤醒阻塞 I/O 由调用方或适配器负责。
    /// Idempotently marks cancellation; callers or adapters are responsible for waking blocked I/O.
    void cancel() const noexcept;
    /// 查询自身或祖先是否已取消，不阻塞等待取消。
    /// Polls for cancellation of this token or any ancestor without waiting.
    [[nodiscard]] bool isCancelled() const noexcept;
    /// 创建独立的子取消范围；取消它不会影响父令牌或兄弟令牌。
    /// Creates a child scope whose cancellation does not affect its parent or siblings.
    [[nodiscard]] CancellationToken child() const;
    /// 共享对取消状态的观察权，不授予取消当前范围的权限。
    /// Shares observation of cancellation without granting authority to cancel this scope.
    [[nodiscard]] CancellationView observe() const noexcept;

private:
    struct State;
    explicit CancellationToken(std::shared_ptr<State> state) noexcept;

    std::shared_ptr<State> state_;
};

/// 可持有的只读取消视图；保留共享状态，不暴露父令牌控制权。
/// Owning, read-only cancellation view that does not expose control of its parent token.
class CancellationView {
public:
    CancellationView() noexcept = default;
    [[nodiscard]] bool isCancelled() const noexcept { return token_.isCancelled(); }
    /// 子任务可单独取消；不会影响该视图或其他子任务。
    /// A child task can cancel itself without affecting this view or sibling tasks.
    [[nodiscard]] CancellationToken child() const { return token_.child(); }

private:
    friend class CancellationToken;
    explicit CancellationView(const CancellationToken& token) noexcept : token_(token) {}

    CancellationToken token_;
};

/// 重试额度的值快照，分别记录尝试、重定向和退避时长。
/// Value snapshot of the remaining attempts, redirects, and backoff duration.
struct RetryLimits {
    std::uint32_t  attemptsRemaining  = 0;
    std::uint32_t  redirectsRemaining = 0;
    SteadyDuration backoffRemaining{};
};

/// 同一个操作的所有副本共享并发安全的重试额度，默认额度为零。
/// Copies of an operation share one synchronized retry budget, empty by default.
class RetryBudget {
public:
    RetryBudget();
    explicit RetryBudget(RetryLimits limits);
    RetryBudget(const RetryBudget&) noexcept            = default;
    RetryBudget& operator=(const RetryBudget&) noexcept = default;

    /// 获取仅用于观察的快照；实际预留应调用对应的扣减方法。
    /// Reads an observational snapshot; use a take method to reserve budget.
    [[nodiscard]] RetryLimits remaining() const;
    /// 扣减一次尝试；额度不足时返回 false，不修改预算。
    /// Takes one attempt; returns false without changing the budget if exhausted.
    [[nodiscard]] bool takeAttempt() const;
    /// 扣减一次重定向；额度不足时返回 false，不修改预算。
    /// Takes one redirect; returns false without changing the budget if exhausted.
    [[nodiscard]] bool takeRedirect() const;
    /// 扣减退避时长；负时长或额度不足时返回 false。
    /// Takes backoff time; returns false for a negative duration or insufficient budget.
    [[nodiscard]] bool takeBackoff(SteadyDuration duration) const;

private:
    struct State;
    std::shared_ptr<State> state_;
};

/// 跨执行域携带操作身份、取消、截止时间和播放/账号作用域。
/// Carries operation identity, cancellation, deadline, and playback/account scope across domains.
struct OperationContext {
    OperationId                       operationId;
    std::optional<OperationId>        parentOperationId  = std::nullopt;
    std::optional<PlaybackSessionId>  playbackSessionId  = std::nullopt;
    std::optional<PlaybackGeneration> playbackGeneration = std::nullopt;
    /// 必须为根操作设置有效截止时间；默认值表示已到期。
    /// Set an explicit deadline for root operations; the default is already expired.
    SteadyTimePoint           deadline = SteadyTimePoint::min();
    CancellationToken         cancellation;
    RetryBudget               retryBudget;
    std::optional<ProviderId> provider = std::nullopt;
    std::optional<AccountId>  account  = std::nullopt;
    /// 账号授权的代次，用于识别旧授权下的请求结果。
    /// Account authorization epoch used to identify results from stale authorization.
    std::uint64_t authEpoch = 0;

    /// 保留业务作用域，共享预算，独立取消；子 deadline 不得晚于父 deadline。
    /// Inherits scope and budget, with child cancellation and a deadline no later than the parent.
    [[nodiscard]] OperationContext makeChild(OperationId childId, SteadyTimePoint requestedDeadline) const;

    /// 开始新工作前检查；优先报取消，达到 deadline 即到期。
    /// Preflight for new work: cancellation takes precedence; now >= deadline means expired.
    /// 不用于判断已开始的外部操作是否产生了副作用。
    /// Does not determine whether already-started external work produced side effects.
    [[nodiscard]] Result<void> checkActive(SteadyTimePoint now) const;
};

}  // namespace toneferry::core::domain
