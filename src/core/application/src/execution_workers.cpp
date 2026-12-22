module ToneFerry.Core.Application;

import std;
import ToneFerry.Core.Domain;

namespace tone_ferry::core::application
{
namespace
{
constexpr std::array kPolicies{kMusicDomain, kAudioDomain, kDatabaseDomain, kPluginDomain};

struct Task
{
    WorkerDomain             target_;
    domain::OperationContext context_;
    DomainWork               work_;
    DomainCompletion         completion_;
    bool                     replyOnDatabase_{};
    Status                   result_{};
};

struct LifecycleCall
{
    const std::function<Status()>& action_;
    Status                         result_{};
    std::exception_ptr             exception_{};

    void invoke() noexcept
    {
        try
        {
            result_ = action_();
        }
        catch (...)
        {
            exception_ = std::current_exception();
        }
    }
};

struct Lane
{
    LifecycleCall*          lifecycle_{};
    std::list<Task>         pending_;
    std::size_t             outstanding_{};
    std::condition_variable ready_;
    std::jthread            thread_;
};

Status execute(Task& task, std::stop_token stop)
{
    if (auto active = task.context_.check_active(domain::SteadyTimePoint::clock::now()); !active)
    {
        return active;
    }
    if (stop.stop_requested())
    {
        return std::unexpected(domain::ServiceError{.code_        = domain::ErrorCode::Cancelled,
                                                    .messageKey_  = "execution.stopping",
                                                    .provider_    = task.context_.provider_,
                                                    .safeDetails_ = {}});
    }
    return task.work_(task.context_, stop);
}
} /* namespace */

struct ExecutionWorkers::State
{
    std::mutex                         mutex_;
    std::array<Lane, kPolicies.size()> lanes_;
    std::list<Task>                    completed_;
    std::condition_variable            resultReady_;
    std::stop_source                   stopping_;
    bool                               accepting_{};
    bool                               exiting_{};
    std::size_t                        outstanding_{};

    void run(Lane& lane)
    {
        for (;;)
        {
            std::list<Task> current;
            {
                std::unique_lock lock{mutex_};
                lane.ready_.wait(lock, [&] { return exiting_ || lane.lifecycle_ || !lane.pending_.empty(); });
                if (auto* call{lane.lifecycle_})
                {
                    lock.unlock();
                    call->invoke();
                    lock.lock();
                    lane.lifecycle_ = nullptr;
                    resultReady_.notify_one();
                    continue;
                }
                if (lane.pending_.empty())
                {
                    return;
                }
                current.splice(current.end(), lane.pending_, lane.pending_.begin());
            }
            auto& task = current.front();
            try
            {
                task.result_ = execute(task, stopping_.get_token());
            }
            catch (...)
            {
                task.result_ = std::unexpected(domain::ServiceError{.code_        = domain::ErrorCode::Internal,
                                                                    .messageKey_  = "execution.task_exception",
                                                                    .safeDetails_ = {}});
            }
            /* Release work-owned resources on this lane, before publishing completion. */
            task.work_ = nullptr;
            if (!task.result_ && !task.result_.error().operation_)
            {
                task.result_.error().operation_ = task.context_.operationId_;
            }
            /* en: Plugin already waits on a private reply. Settle it without the lock, then release its
             * admission slot. Shutdown must still wait for the reply and its captures to finish.
             * zh_CN: Plugin 已在等待专属应答。在锁外完成应答并释放捕获资源后才归还准入名额，
             * 关停仍须等待应答结束。 */
            if (task.replyOnDatabase_)
            {
                task.completion_(task.context_.operationId_, std::move(task.result_));
                current.clear();
                std::lock_guard lock{mutex_};
                --lane.outstanding_;
                --outstanding_;
            }
            else
            {
                std::lock_guard lock{mutex_};
                completed_.splice(completed_.end(), current);
            }
            resultReady_.notify_one();
        }
    }
};

ExecutionWorkers::ExecutionWorkers() : state_(std::make_unique<State>())
{
}

ExecutionWorkers::~ExecutionWorkers() = default;

void ExecutionWorkers::start()
{
    for (auto& lane : state_->lanes_)
    {
        lane.thread_ = std::jthread([this, &lane] { state_->run(lane); });
    }
}

void ExecutionWorkers::open_admission()
{
    std::lock_guard lock{state_->mutex_};
    state_->accepting_ = true;
}

Status ExecutionWorkers::run_lifecycle(WorkerDomain target, const std::function<Status()>& action)
{
    LifecycleCall call{action};
    auto&         lane{state_->lanes_[std::to_underlying(target)]};
    {
        std::unique_lock lock{state_->mutex_};
        lane.lifecycle_ = &call;
        lane.ready_.notify_one();
        state_->resultReady_.wait(lock, [&] { return lane.lifecycle_ == nullptr; });
    }
    if (call.exception_)
    {
        std::rethrow_exception(call.exception_);
    }
    return std::move(call.result_);
}

Status ExecutionWorkers::post(WorkerDomain target, domain::OperationContext context, DomainWork work,
                              DomainCompletion completion, bool replyOnDatabase)
{
    const auto index = std::to_underlying(target);
    if (index >= kPolicies.size() || !work || !completion)
    {
        return std::unexpected(domain::ServiceError{.code_        = domain::ErrorCode::InvalidArgument,
                                                    .messageKey_  = "execution.invalid_task",
                                                    .operation_   = context.operationId_,
                                                    .safeDetails_ = {}});
    }
    auto&           lane   = state_->lanes_[index];
    const auto      policy = kPolicies[index];
    std::list<Task> incoming;
    incoming.emplace_back(target, context, std::move(work), std::move(completion), replyOnDatabase);
    {
        std::lock_guard lock{state_->mutex_};
        auto admitted = policy.check_admission(context, domain::SteadyTimePoint::clock::now(), lane.pending_.size(),
                                               state_->accepting_);
        if (!admitted)
        {
            return admitted;
        }
        /* One running slot in addition to the ordinary waiting slots; completed tasks keep their slot until delivery. */
        if (lane.outstanding_ >= policy.queueCapacity_ + 1)
        {
            return std::unexpected(domain::ServiceError{
                .code_        = domain::ErrorCode::Busy,
                .messageKey_  = "execution.completion_full",
                .retryable_   = true,
                .provider_    = context.provider_,
                .operation_   = context.operationId_,
                .safeDetails_ = {{"domain", std::string{policy.name_}},
                                 {"queueDepth", std::to_string(lane.pending_.size())},
                                 {"queueCapacity", std::to_string(policy.queueCapacity_)}}
            });
        }
        lane.pending_.splice(lane.pending_.end(), incoming);
        ++lane.outstanding_;
        ++state_->outstanding_;
    }
    lane.ready_.notify_one();
    return {};
}

bool ExecutionWorkers::deliver_one(bool wait)
{
    std::list<Task> delivery;
    {
        std::unique_lock lock{state_->mutex_};
        if (wait)
        {
            state_->resultReady_.wait(lock, [&] { return !state_->completed_.empty() || !state_->outstanding_; });
        }
        if (state_->completed_.empty())
        {
            return false;
        }
        delivery.splice(delivery.end(), state_->completed_, state_->completed_.begin());
        --state_->lanes_[std::to_underlying(delivery.front().target_)].outstanding_;
        --state_->outstanding_;
    }
    auto& task = delivery.front();
    task.completion_(task.context_.operationId_, std::move(task.result_));
    return true;
}

void ExecutionWorkers::close_admission() noexcept
{
    std::lock_guard lock{state_->mutex_};
    state_->accepting_ = false;
}

void ExecutionWorkers::cancel_and_drain() noexcept
{
    state_->stopping_.request_stop();
    while (deliver_one(true))
    {
    }
}

void ExecutionWorkers::join() noexcept
{
    {
        std::lock_guard lock{state_->mutex_};
        state_->exiting_ = true;
    }
    for (auto& lane : state_->lanes_)
    {
        lane.ready_.notify_one();
        if (lane.thread_.joinable())
        {
            lane.thread_.join();
        }
    }
}

} /* namespace tone_ferry::core::application */
