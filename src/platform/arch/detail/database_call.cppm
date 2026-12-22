export module ToneFerry.Platform.Arch.Detail.DatabaseCall;

import std;
import ToneFerry.Core.Application;
import ToneFerry.Core.Domain;

namespace tone_ferry::platform::arch::detail
{
namespace app    = core::application;
namespace domain = core::domain;
using namespace std::chrono_literals;

/** en: Submit owned work to the Database lane and wait for its result, cancellation, or deadline on Plugin.
 * The submitter follows CompositionRoot::post_database_reply's work and reply contract. The action may finish after return.
 * zh_CN: 将自有任务投递到 Database 域，在 Plugin 域等待结果、取消或截止时间。
 * 投递方遵循 CompositionRoot::post_database_reply 的任务和应答契约。任务可能在调用返回后完成。
 */
export template <typename Post, typename Action>
[[nodiscard]] auto on_database(const Post& post, const domain::OperationContext& context, Action action)
    -> std::invoke_result_t<Action>
{
    using Result = std::invoke_result_t<Action>;

    /* en: The task owns its arguments. Publish directly from Database so Plugin never waits for the UI to poll.
       zh_CN: 任务拥有全部参数；由 Database 直接交付，使 Plugin 不必等待 UI 轮询。 */
    struct Reply
    {
        std::promise<Result> result_;
        std::mutex           startMutex_;
        bool                 startOrCancel_{};
    };

    auto reply{std::make_shared<Reply>()};
    auto ready{reply->result_.get_future()};
    auto posted{post(
        context,
        [reply, action = std::move(action)](const domain::OperationContext& current, std::stop_token) -> app::Status {
            if constexpr (std::same_as<Result, app::Status>)
            {
                /* en: The lane preflight can race with cancellation. Check again when claiming the write;
                 * the waiter must not see it as started until that check passes.
                 * zh_CN: 执行域预检可能与取消并发。取得写入执行权时再次检查；通过后等待方才能认为写入已开始。 */
                const std::lock_guard lock{reply->startMutex_};
                if (reply->startOrCancel_)
                    return {};
                if (auto active{current.check_active(domain::SteadyTimePoint::clock::now())}; !active)
                {
                    reply->result_.set_value(std::move(active));
                    return {};
                }
                reply->startOrCancel_ = true;
            }
            reply->result_.set_value(action());
            return {};
        },
        [reply](domain::OperationId, app::Status result) noexcept {
            if (!result)
                reply->result_.set_value(std::unexpected{std::move(result.error())});
        })};
    if (!posted)
        return std::unexpected{std::move(posted.error())};
    for (;;)
    {
        const auto now{domain::SteadyTimePoint::clock::now()};
        if (ready.wait_until(std::min(context.deadline_, now + 5ms)) == std::future_status::ready)
            return ready.get();
        if (auto active{context.check_active(domain::SteadyTimePoint::clock::now())}; !active)
        {
            /* en: Cancellation cannot undo an already-running write. Do not promise rollback or retry.
               zh_CN: 取消不能撤销正在执行的写入；不得声称已回滚或自动重试。 */
            if constexpr (std::same_as<Result, app::Status>)
            {
                bool started{};
                {
                    const std::lock_guard lock{reply->startMutex_};
                    started = std::exchange(reply->startOrCancel_, true);
                }
                if (ready.wait_for(0ms) == std::future_status::ready)
                    return ready.get();
                if (started)
                {
                    return std::unexpected{
                        domain::ServiceError{.code_        = domain::ErrorCode::OutcomeUnknown,
                                             .messageKey_  = "plugin.storage_commit_unconfirmed",
                                             .operation_   = context.operationId_,
                                             .safeDetails_ = {}}
                    };
                }
            }
            return std::unexpected{std::move(active.error())};
        }
    }
}

} /* namespace tone_ferry::platform::arch::detail */
