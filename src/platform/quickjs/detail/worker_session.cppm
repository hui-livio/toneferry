module ToneFerry.Platform.QuickJS:WorkerSession;

import std;
import :StartupProcess;
import :WorkerChannel;
import ToneFerry.Core.Domain;
import ToneFerry.Core.Plugin;
import ToneFerry.Platform.QuickJS.Protocol;

namespace tone_ferry::platform::quickjs::detail
{
namespace domain = core::domain;
namespace plugin = core::plugin;

inline constexpr auto kLifecycleLimit{std::chrono::seconds{5}};

[[nodiscard]] domain::Result<void> decode_reply(const StartupReply& reply, const WorkerWait& wait);

[[nodiscard]] constexpr bool log_matches(LogEvent actual, LogEvent expected) noexcept
{
    return actual == LogEvent::None || actual == expected;
}

struct WorkerInfo
{
    std::string version_;
    LogEvent    log_{};
};

/* en: Only the command decoder knows whether a failed exchange left the protocol synchronized.
   zh_CN: 只有命令解码方知道失败后协议是否仍同步。 */
struct ExchangeResult
{
    domain::Result<void> status_;
    bool                 reusable_{};
};

/** en: Own the worker and cache shutdown on the serialized Plugin domain. Start once before use.
 * zh_CN: 在串行 Plugin 域持有单个 Worker 并缓存关停结果。使用前只启动一次。 */
class WorkerSession
{
public:
    [[nodiscard]] domain::Result<WorkerInfo> start(const std::filesystem::path&                   trustedWorker,
                                                   std::span<const std::byte>                     archive,
                                                   const std::optional<plugin::Ed25519PublicKey>& officialKey,
                                                   const WorkerWait&                              wait);

    [[nodiscard]] bool channel_open() const noexcept
    {
        return channel_ && channel_->get() >= 0;
    }

    /** en: Borrow the channel synchronously. Reject reentry and close on exceptions or incomplete exchanges.
     * zh_CN: 同步借用通道。拒绝重入，在异常或交互未完成时关闭通道。 */
    template <typename Exchange>
        requires requires(Exchange& exchange, const WorkerChannel& io) {
            { exchange(io) } -> std::same_as<ExchangeResult>;
        }
    [[nodiscard]] domain::Result<void> run(const WorkerWait& wait, Exchange&& exchange)
    {
        if (calling_)
            return wait.fail(domain::ErrorCode::Busy, "plugin.runtime_provider_call_in_progress");
        if (!channel_open())
            return wait.fail(domain::ErrorCode::InvalidState, "plugin.runtime_provider_session_closed");

        struct EndCall
        {
            WorkerSession& session_;
            bool           finished_{};

            ~EndCall()
            {
                if (!finished_)
                    static_cast<void>(session_.close());
                session_.calling_ = false;
            }
        } guard{*this};

        calling_ = true;
        const WorkerChannel io{*channel_, wait};
        auto                result{exchange(io)};
        guard.finished_ = true;
        if (!result.reusable_)
            return report_cleanup(std::move(result.status_), close());
        return std::move(result.status_);
    }

    /** en: Repeat the cached outcome without replaying the disposal event.
     * zh_CN: 重复关停返回缓存结果，不重放释放事件。 */
    [[nodiscard]] domain::Result<LogEvent> shutdown(const WorkerWait& wait);

private:
    [[nodiscard]] Cleanup close() noexcept
    {
        channel_->close();
        return worker_.stop();
    }

    WorkerProcess                       worker_;
    std::optional<Fd>                   channel_;
    std::optional<domain::Result<void>> shutdownResult_;
    bool                                calling_{};
};

} /* namespace tone_ferry::platform::quickjs::detail */
