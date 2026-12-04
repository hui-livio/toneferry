export module ToneFerry.Platform.QuickJS.Worker;

import std;
import ToneFerry.Core.Domain;
import ToneFerry.Core.Plugin;

export namespace tone_ferry::platform::quickjs::detail {

[[nodiscard]] core::domain::Result<void> run_official_plugin_startup(std::span<const std::byte>            archive,
                                                                     const core::plugin::Ed25519PublicKey& officialKey);

} /* namespace tone_ferry::platform::quickjs::detail */
