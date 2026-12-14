export module ToneFerry.Platform.QuickJS.Worker:Api;

import std;
import ToneFerry.Core.Domain;
import ToneFerry.Core.Plugin;
import ToneFerry.Platform.QuickJS.Protocol;

export namespace tone_ferry::platform::quickjs::detail
{

/** 由 Worker 主程序管理连接。空指针表示执行一次性启动检查。 */
struct SessionIo
{
    bool (*read_)(std::span<std::byte>) noexcept;
    bool (*write_)(std::span<const std::byte>) noexcept;
};

[[nodiscard]] StartupReply encode_reply(const core::domain::Result<void>& status) noexcept;

[[nodiscard]] core::domain::Result<void> run_official_plugin(std::vector<std::byte>                archive,
                                                             const core::plugin::Ed25519PublicKey& officialKey,
                                                             const SessionIo* session, LogEvent& finalLog);

} /* namespace tone_ferry::platform::quickjs::detail */
