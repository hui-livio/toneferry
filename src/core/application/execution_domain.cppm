export module toneferry.core.application:execution_domain;

import std;
import toneferry.core.domain;

export namespace toneferry::core::application {

/**
 * @brief Limits queued ordinary work.
 * zh_CN: 限额只统计 ToneFerry 管理的待执行普通工作，不包括正在运行的操作。
 */
struct ExecutionDomainPolicy {
    std::string_view name;
    std::size_t      queueCapacity;

    /**
     * @brief Checks admission for ordinary work.
     * zh_CN: 生产者必须在同一把队列锁内检查准入并入队，真正执行前再检查一次操作上下文。
     * zh_CN: 每个已接收操作都须预留终态结果的交付容量。
     * zh_CN: 即使取消、到期或关闭普通工作入口，终态仍须交给拥有者，不受此准入检查限制。
     */
    [[nodiscard]] domain::Result<void> checkAdmission(const domain::OperationContext& context,
                                                      domain::SteadyTimePoint now, std::size_t queueDepth,
                                                      bool accepting) const {
        if (auto active = context.checkActive(now); !active) {
            return active;
        }
        if (accepting && queueDepth < queueCapacity) {
            return {};
        }
        return std::unexpected(domain::ServiceError{
            .code       = accepting ? domain::ErrorCode::Busy : domain::ErrorCode::InvalidState,
            .messageKey = accepting ? "execution.queue_full" : "execution.admission_closed",
            .retryable  = accepting,
            .provider   = context.provider,
            .operation  = context.operationId,
            .safeDetails =
                {
                              {"domain", std::string{name}},
                              {"queueDepth", std::to_string(queueDepth)},
                              {"queueCapacity", std::to_string(queueCapacity)},
                              },
        });
    }
};

inline constexpr ExecutionDomainPolicy uiDomain{"ui", 64};
inline constexpr ExecutionDomainPolicy musicDomain{"music", 128};
inline constexpr ExecutionDomainPolicy audioDomain{"audio", 32};
inline constexpr ExecutionDomainPolicy databaseDomain{"database", 64};
inline constexpr ExecutionDomainPolicy pluginDomain{"plugin", 16};

enum class WorkerDomain : std::uint8_t { Music, Audio, Database, Plugin };

/** Work executes on the domain thread. Blocking work must observe stop and its operation deadline. */
using DomainWork = std::move_only_function<domain::Result<void>(const domain::OperationContext&, std::stop_token)>;
/** Delivered once on the composition owner, including during shutdown. */
using DomainCompletion = std::move_only_function<void(domain::OperationId, domain::Result<void>) noexcept>;

class CompositionRoot;

class ExecutionWorkers {
    friend class CompositionRoot;
    ExecutionWorkers();
    ~ExecutionWorkers();
    void start();
    void openAdmission();
    /** Synchronous, owner-only control call before admission or after ordinary work is drained. */
    [[nodiscard]] domain::Result<void> runDatabaseLifecycle(const std::function<domain::Result<void>()>& action);
    [[nodiscard]] domain::Result<void> post(WorkerDomain target, domain::OperationContext context, DomainWork work,
                                            DomainCompletion completion);
    [[nodiscard]] bool deliverOne(bool wait);
    void closeAdmission() noexcept;
    void cancelAndDrain() noexcept;
    void join() noexcept;

    struct State;
    std::unique_ptr<State> state_;
};

inline constexpr auto defaultShutdownBudget = std::chrono::seconds{5};

} /* namespace toneferry::core::application */
