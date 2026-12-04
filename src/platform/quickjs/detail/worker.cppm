export module toneferry.platform.quickjs.worker;

import std;
import toneferry.core.domain;
import toneferry.core.plugin;

export namespace toneferry::platform::quickjs::detail {

[[nodiscard]] core::domain::Result<void> runOfficialPluginStartup(std::span<const std::byte>            archive,
                                                                  const core::plugin::Ed25519PublicKey& officialKey);

} /* namespace toneferry::platform::quickjs::detail */
