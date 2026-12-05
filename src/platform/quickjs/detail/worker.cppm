export module ToneFerry.Platform.QuickJS.Worker;

import std;
import ToneFerry.Core.Domain;
import ToneFerry.Core.Plugin;

export namespace tone_ferry::platform::quickjs::detail {

/** 握手成功后通知宿主并等待关停。空指针表示执行一次性启动检查。 */
using AwaitShutdown = bool (*)() noexcept;

[[nodiscard]] core::domain::Result<void> run_official_plugin(std::vector<std::byte>                archive,
                                                             const core::plugin::Ed25519PublicKey& officialKey,
                                                             AwaitShutdown                         awaitShutdown);

} /* namespace tone_ferry::platform::quickjs::detail */
