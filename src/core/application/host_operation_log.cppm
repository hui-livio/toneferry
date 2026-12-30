export module ToneFerry.Core.Application:HostOperationLog;

import std;
import ToneFerry.Core.Domain;

export namespace tone_ferry::core::application
{

/**
 * @brief Allowlisted operations at the host lifecycle boundary.
 * zh_CN: 宿主生命周期日志只接受预定义操作，不接受自由文本。
 */
enum class HostOperation : std::uint8_t
{
    Start,
    Dispatch,
    Shutdown
};

/**
 * @brief Formats one JSON object without a line terminator, for the caller's diagnostic sink.
 * zh_CN: 时间戳为 UTC Unix 毫秒，耗时来自单调时钟；失败时仅保留稳定错误码，不序列化错误详情。
 */
[[nodiscard]] std::string format_host_operation_log(HostOperation operation, domain::OperationId requestId,
                                                    domain::UtcTimePoint finishedAt, domain::SteadyDuration elapsed,
                                                    const domain::Result<void>& result);

/**
 * en: Log one completion. Action exceptions or ID failures return false and log Internal.
 * On ID failure requestId is null and only Shutdown runs.
 * zh_CN: 记录一次终态。操作异常或标识生成失败时返回 false 并记录 Internal。
 * 标识生成失败时 requestId 为 null，仅执行 Shutdown。
 */
[[nodiscard]] bool run_logged_host_operation(std::ostream& sink, HostOperation operation,
                                             const std::function<domain::Result<void>()>& action);

/**
 * en: Run the dispatch synchronously with the log ID. ID failure skips dispatch, logs Internal and returns false.
 * zh_CN: 使用日志标识同步分发。生成失败时跳过分发，记录 Internal 并返回 false。
 */
[[nodiscard]] bool run_logged_host_dispatch(std::ostream&                                                   sink,
                                            const std::function<domain::Result<void>(domain::OperationId)>& action);

/** Reuses the caller's operation ID when logging an application command. */
[[nodiscard]] bool run_logged_host_operation(std::ostream& sink, HostOperation operation, domain::OperationId requestId,
                                             const std::function<domain::Result<void>()>& action);

} /* namespace tone_ferry::core::application */
