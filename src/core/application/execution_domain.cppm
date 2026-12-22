export module ToneFerry.Core.Application:ExecutionDomain;

import std;
import ToneFerry.Core.Domain;

export namespace tone_ferry::core::application
{

/**
 * @brief Limits queued ordinary work.
 * zh_CN: 限额只统计 ToneFerry 管理的待执行普通工作，不包括正在运行的操作。
 */
struct ExecutionDomainPolicy
{
    std::string_view name_;
    std::size_t      queueCapacity_;

    /**
     * @brief Checks admission for ordinary work.
     * zh_CN: 生产者必须在同一把队列锁内检查准入并入队，真正执行前再检查一次操作上下文。
     * zh_CN: 每个已接收操作都须预留终态结果的交付容量。
     * zh_CN: 即使取消、到期或关闭普通工作入口，终态仍须交给拥有者，不受此准入检查限制。
     */
    [[nodiscard]] domain::Result<void> check_admission(const domain::OperationContext& context,
                                                       domain::SteadyTimePoint now, std::size_t queueDepth,
                                                       bool accepting) const
    {
        if (auto active = context.check_active(now); !active)
        {
            return active;
        }
        if (accepting && queueDepth < queueCapacity_)
        {
            return {};
        }
        return std::unexpected(domain::ServiceError{
            .code_       = accepting ? domain::ErrorCode::Busy : domain::ErrorCode::InvalidState,
            .messageKey_ = accepting ? "execution.queue_full" : "execution.admission_closed",
            .retryable_  = accepting,
            .provider_   = context.provider_,
            .operation_  = context.operationId_,
            .safeDetails_ =
                {
                               {"domain", std::string{name_}},
                               {"queueDepth", std::to_string(queueDepth)},
                               {"queueCapacity", std::to_string(queueCapacity_)},
                               },
        });
    }
};

inline constexpr ExecutionDomainPolicy kUiDomain{"ui", 64};
inline constexpr ExecutionDomainPolicy kMusicDomain{"music", 128};
inline constexpr ExecutionDomainPolicy kAudioDomain{"audio", 32};
inline constexpr ExecutionDomainPolicy kDatabaseDomain{"database", 64};
inline constexpr ExecutionDomainPolicy kPluginDomain{"plugin", 16};

enum class WorkerDomain : std::uint8_t
{
    Music,
    Audio,
    Database,
    Plugin
};

/** Work executes on the domain thread. Blocking work must observe stop and its operation deadline. */
using DomainWork = std::move_only_function<domain::Result<void>(const domain::OperationContext&, std::stop_token)>;
/** en: Delivered once, including on shutdown. Ordinary posts use the owner thread. Explicit database
 * replies run on Database and must not access owner state.
 * zh_CN: 包括关停时在内仅交付一次。普通投递由拥有者线程交付，显式数据库应答在 Database 域运行，禁止操作拥有者状态。 */
using DomainCompletion = std::move_only_function<void(domain::OperationId, domain::Result<void>) noexcept>;

class CompositionRoot;

class ExecutionWorkers
{
    friend class CompositionRoot;
    ExecutionWorkers();
    ~ExecutionWorkers();
    void start();
    void open_admission();
    /** Synchronous, owner-only control call before admission or after ordinary work is drained. */
    [[nodiscard]] domain::Result<void> run_lifecycle(WorkerDomain                                 target,
                                                     const std::function<domain::Result<void>()>& action);
    [[nodiscard]] domain::Result<void> post(WorkerDomain target, domain::OperationContext context, DomainWork work,
                                            DomainCompletion completion, bool replyOnDatabase = false);
    [[nodiscard]] bool deliver_one(bool wait);
    void close_admission() noexcept;
    void cancel_and_drain() noexcept;
    void join() noexcept;

    struct State;
    std::unique_ptr<State> state_;
};

inline constexpr auto kDefaultShutdownBudget = std::chrono::seconds{5};

} /* namespace tone_ferry::core::application */
