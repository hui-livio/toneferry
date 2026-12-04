module toneferry.core.application;

import std;
import toneferry.core.domain;

namespace toneferry::core::application {
namespace {
constexpr std::array policies{musicDomain, audioDomain, databaseDomain, pluginDomain};

struct Task {
    WorkerDomain             target;
    domain::OperationContext context;
    DomainWork               work;
    DomainCompletion         completion;
    Status                   result{};
};

struct DatabaseCall {
    const std::function<Status()>& action;
    Status                         result{};
    std::exception_ptr             exception{};

    void invoke() noexcept {
        try {
            result = action();
        } catch (...) {
            exception = std::current_exception();
        }
    }
};

struct Lane {
    DatabaseCall*           lifecycle{};
    std::list<Task>         pending;
    std::size_t             outstanding{};
    std::condition_variable ready;
    std::jthread            thread;
};

Status execute(Task& task, std::stop_token stop) {
    if (auto active = task.context.checkActive(domain::SteadyTimePoint::clock::now()); !active) {
        return active;
    }
    if (stop.stop_requested()) {
        return std::unexpected(domain::ServiceError{.code        = domain::ErrorCode::Cancelled,
                                                    .messageKey  = "execution.stopping",
                                                    .provider    = task.context.provider,
                                                    .safeDetails = {}});
    }
    return task.work(task.context, stop);
}
} /* namespace */

struct ExecutionWorkers::State {
    std::mutex                        mutex;
    std::array<Lane, policies.size()> lanes;
    std::list<Task>                   completed;
    std::condition_variable           resultReady;
    std::stop_source                  stopping;
    bool                              accepting{};
    bool                              exiting{};
    std::size_t                       outstanding{};

    void run(Lane& lane) {
        for (;;) {
            std::list<Task> current;
            {
                std::unique_lock lock{mutex};
                lane.ready.wait(lock, [&] { return exiting || lane.lifecycle || !lane.pending.empty(); });
                if (auto* call{lane.lifecycle}) {
                    lock.unlock();
                    call->invoke();
                    lock.lock();
                    lane.lifecycle = nullptr;
                    resultReady.notify_one();
                    continue;
                }
                if (lane.pending.empty()) {
                    return;
                }
                current.splice(current.end(), lane.pending, lane.pending.begin());
            }
            auto& task = current.front();
            try {
                task.result = execute(task, stopping.get_token());
            } catch (...) {
                task.result = std::unexpected(domain::ServiceError{
                    .code = domain::ErrorCode::Internal, .messageKey = "execution.task_exception", .safeDetails = {}});
            }
            /* Release work-owned resources on this lane, before publishing completion. */
            task.work = nullptr;
            if (!task.result && !task.result.error().operation) {
                task.result.error().operation = task.context.operationId;
            }
            {
                std::lock_guard lock{mutex};
                completed.splice(completed.end(), current);
            }
            resultReady.notify_one();
        }
    }
};

ExecutionWorkers::ExecutionWorkers() : state_(std::make_unique<State>()) {}
ExecutionWorkers::~ExecutionWorkers() = default;

void ExecutionWorkers::start() {
    for (auto& lane : state_->lanes) {
        lane.thread = std::jthread([this, &lane] { state_->run(lane); });
    }
}

void ExecutionWorkers::openAdmission() {
    std::lock_guard lock{state_->mutex};
    state_->accepting = true;
}

Status ExecutionWorkers::runDatabaseLifecycle(const std::function<Status()>& action) {
    DatabaseCall call{action};
    auto&        lane{state_->lanes[std::to_underlying(WorkerDomain::Database)]};
    {
        std::unique_lock lock{state_->mutex};
        lane.lifecycle = &call;
        lane.ready.notify_one();
        state_->resultReady.wait(lock, [&] { return lane.lifecycle == nullptr; });
    }
    if (call.exception) {
        std::rethrow_exception(call.exception);
    }
    return std::move(call.result);
}

Status ExecutionWorkers::post(WorkerDomain target, domain::OperationContext context, DomainWork work,
                              DomainCompletion completion) {
    const auto index = std::to_underlying(target);
    if (index >= policies.size() || !work || !completion) {
        return std::unexpected(domain::ServiceError{.code        = domain::ErrorCode::InvalidArgument,
                                                    .messageKey  = "execution.invalid_task",
                                                    .operation   = context.operationId,
                                                    .safeDetails = {}});
    }
    auto&           lane   = state_->lanes[index];
    const auto      policy = policies[index];
    std::list<Task> incoming;
    incoming.emplace_back(target, context, std::move(work), std::move(completion));
    {
        std::lock_guard lock{state_->mutex};
        auto admitted = policy.checkAdmission(context, domain::SteadyTimePoint::clock::now(), lane.pending.size(),
                                              state_->accepting);
        if (!admitted) {
            return admitted;
        }
        /* One running slot in addition to the ordinary waiting slots; completed tasks keep their slot until delivery. */
        if (lane.outstanding >= policy.queueCapacity + 1) {
            return std::unexpected(domain::ServiceError{
                .code        = domain::ErrorCode::Busy,
                .messageKey  = "execution.completion_full",
                .retryable   = true,
                .provider    = context.provider,
                .operation   = context.operationId,
                .safeDetails = {{"domain", std::string{policy.name}},
                                {"queueDepth", std::to_string(lane.pending.size())},
                                {"queueCapacity", std::to_string(policy.queueCapacity)}}
            });
        }
        lane.pending.splice(lane.pending.end(), incoming);
        ++lane.outstanding;
        ++state_->outstanding;
    }
    lane.ready.notify_one();
    return {};
}

bool ExecutionWorkers::deliverOne(bool wait) {
    std::list<Task> delivery;
    {
        std::unique_lock lock{state_->mutex};
        if (wait) {
            state_->resultReady.wait(lock, [&] { return !state_->completed.empty() || !state_->outstanding; });
        }
        if (state_->completed.empty()) {
            return false;
        }
        delivery.splice(delivery.end(), state_->completed, state_->completed.begin());
        --state_->lanes[std::to_underlying(delivery.front().target)].outstanding;
        --state_->outstanding;
    }
    auto& task = delivery.front();
    task.completion(task.context.operationId, std::move(task.result));
    return true;
}

void ExecutionWorkers::closeAdmission() noexcept {
    std::lock_guard lock{state_->mutex};
    state_->accepting = false;
}

void ExecutionWorkers::cancelAndDrain() noexcept {
    state_->stopping.request_stop();
    while (deliverOne(true)) {
    }
}

void ExecutionWorkers::join() noexcept {
    {
        std::lock_guard lock{state_->mutex};
        state_->exiting = true;
    }
    for (auto& lane : state_->lanes) {
        lane.ready.notify_one();
        if (lane.thread.joinable()) {
            lane.thread.join();
        }
    }
}

} /* namespace toneferry::core::application */
