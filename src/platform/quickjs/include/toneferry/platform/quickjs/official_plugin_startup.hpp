#pragma once

#include "toneferry/core/domain/operation_context.hpp"
#include "toneferry/core/plugin/official_plugin_package.hpp"

#include <cstddef>
#include <filesystem>
#include <optional>
#include <span>

namespace toneferry::platform::quickjs {

/// Synchronously supervises a one-shot Linux worker. Pass the absolute, host-controlled path to the
/// shipped startup worker (never a path from the plugin). The worker starts with an empty environment;
/// its shared libraries must be resolvable without host environment variables. Process creation and
/// deferred reaping use bounded background supervision. On timeout or cancellation the caller can
/// return during either phase; workerCleanup can be pending_launch, pending_reap, or signal_failed.
/// Do not let other threads auto-reap these children. This is a startup check, not a general-purpose sandbox.
[[nodiscard]] core::domain::Result<void>
checkOfficialPluginStartup(const std::filesystem::path& trustedWorker, std::span<const std::byte> archive,
                           const std::optional<core::plugin::Ed25519PublicKey>& officialKey,
                           const core::domain::OperationContext&                operation);

}  // namespace toneferry::platform::quickjs
