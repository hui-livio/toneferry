export module ToneFerry.Core.Domain:OperationContext;

import std;

import :ServiceError;
import :Identity;

export namespace tone_ferry::core::domain
{

/**
 * @brief Defines clock types for operation timing.
 * zh_CN: deadline 和时长使用单调时钟；对外时间戳使用系统时钟。
 */
using SteadyTimePoint = std::chrono::steady_clock::time_point;
using SteadyDuration  = std::chrono::steady_clock::duration;
using UtcTimePoint    = std::chrono::system_clock::time_point;

class CancellationView;

/**
 * @brief Token copies share state; a child also observes cancellation of any ancestor.
 * zh_CN: 取消令牌的副本共享状态，子令牌还会查询所有祖先的状态。
 */
class CancellationToken
{
public:
    CancellationToken();
    CancellationToken(const CancellationToken&) noexcept            = default;
    CancellationToken& operator=(const CancellationToken&) noexcept = default;

    /**
     * @brief Marks the cancellation scope as canceled.
     * zh_CN: 幂等地标记取消；唤醒阻塞 I/O 由调用方或适配器负责。
     */
    void cancel() const noexcept;
    /**
     * @brief Polls for cancellation of this token or any ancestor without waiting.
     * zh_CN: 查询自身或祖先是否已取消，不阻塞等待取消。
     */
    [[nodiscard]] bool is_cancelled() const noexcept;
    /**
     * @brief Creates an independent child cancellation scope.
     * zh_CN: 创建独立的子取消范围；取消它不会影响父令牌或兄弟令牌。
     */
    [[nodiscard]] CancellationToken child() const;
    /**
     * @brief Returns a read-only view of cancellation state.
     * zh_CN: 共享对取消状态的观察权，不授予取消当前范围的权限。
     */
    [[nodiscard]] CancellationView observe() const noexcept;

private:
    struct State;
    explicit CancellationToken(std::shared_ptr<State> state) noexcept;

    std::shared_ptr<State> state_;
};

/**
 * @brief Owns a read-only view of shared cancellation state.
 * zh_CN: 可持有的只读取消视图；保留共享状态，不暴露父令牌控制权。
 */
class CancellationView
{
public:
    CancellationView() noexcept = default;

    [[nodiscard]] bool is_cancelled() const noexcept
    {
        return token_.is_cancelled();
    }

    /**
     * @brief Creates a cancellation token for a child task.
     * zh_CN: 子任务可单独取消；不会影响该视图或其他子任务。
     */
    [[nodiscard]] CancellationToken child() const
    {
        return token_.child();
    }

private:
    friend class CancellationToken;

    explicit CancellationView(const CancellationToken& token) noexcept : token_(token)
    {
    }

    CancellationToken token_;
};

/**
 * @brief Value snapshot of the remaining attempts, redirects, and backoff duration.
 * zh_CN: 重试额度的值快照，分别记录尝试、重定向和退避时长。
 */
struct RetryLimits
{
    std::uint32_t  attemptsRemaining_  = 0;
    std::uint32_t  redirectsRemaining_ = 0;
    SteadyDuration backoffRemaining_{};
};

/**
 * @brief Copies of an operation share one synchronized retry budget, empty by default.
 * zh_CN: 同一个操作的所有副本共享并发安全的重试额度，默认额度为零。
 */
class RetryBudget
{
public:
    RetryBudget();
    explicit RetryBudget(RetryLimits limits);
    RetryBudget(const RetryBudget&) noexcept            = default;
    RetryBudget& operator=(const RetryBudget&) noexcept = default;

    /**
     * @brief Returns an observational snapshot of the retry budget.
     * zh_CN: 获取仅用于观察的快照；实际预留应调用对应的扣减方法。
     */
    [[nodiscard]] RetryLimits remaining() const;
    /**
     * @brief Reserves one attempt from the retry budget.
     * zh_CN: 扣减一次尝试；额度不足时返回 false，不修改预算。
     */
    [[nodiscard]] bool take_attempt() const;
    /**
     * @brief Reserves one redirect from the retry budget.
     * zh_CN: 扣减一次重定向；额度不足时返回 false，不修改预算。
     */
    [[nodiscard]] bool take_redirect() const;
    /**
     * @brief Reserves backoff time from the retry budget.
     * zh_CN: 扣减退避时长；负时长或额度不足时返回 false。
     */
    [[nodiscard]] bool take_backoff(SteadyDuration duration) const;

private:
    struct State;
    std::shared_ptr<State> state_;
};

/**
 * @brief Carries operation identity, cancellation, deadline, and playback/account scope across domains.
 * zh_CN: 跨执行域携带操作身份、取消、截止时间和播放/账号作用域。
 */
struct OperationContext
{
    OperationId                       operationId_;
    std::optional<OperationId>        parentOperationId_  = std::nullopt;
    std::optional<PlaybackSessionId>  playbackSessionId_  = std::nullopt;
    std::optional<PlaybackGeneration> playbackGeneration_ = std::nullopt;
    /**
     * @brief Carries context across execution domains.
     * zh_CN: 必须为根操作设置有效截止时间；默认值表示已到期。
     */
    SteadyTimePoint           deadline_ = SteadyTimePoint::min();
    CancellationToken         cancellation_;
    RetryBudget               retryBudget_;
    std::optional<ProviderId> provider_ = std::nullopt;
    std::optional<AccountId>  account_  = std::nullopt;
    /**
     * @brief Account authorization epoch used to identify results from stale authorization.
     * zh_CN: 账号授权的代次，用于识别旧授权下的请求结果。
     */
    std::uint64_t authEpoch_ = 0;

    /**
     * @brief Creates a scoped child operation context.
     * zh_CN: 保留业务作用域，共享预算，独立取消；子 deadline 不得晚于父 deadline。
     */
    [[nodiscard]] OperationContext make_child(OperationId childId, SteadyTimePoint requestedDeadline) const;

    /**
     * @brief Checks cancellation and deadline before starting work.
     * zh_CN: 开始新工作前检查；优先报取消，达到 deadline 即到期。
     * zh_CN: 不用于判断已开始的外部操作是否产生了副作用。
     */
    [[nodiscard]] Result<void> check_active(SteadyTimePoint now) const;
};

} /* namespace tone_ferry::core::domain */
