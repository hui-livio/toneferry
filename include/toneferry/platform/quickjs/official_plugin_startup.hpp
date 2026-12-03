#pragma once

#include "toneferry/core/domain/operation_context.hpp"
#include "toneferry/core/plugin/official_plugin_package.hpp"

#include <cstddef>
#include <filesystem>
#include <optional>
#include <span>

namespace toneferry::platform::quickjs {

/**
 * @brief Synchronously checks startup in a one-shot Linux worker.
 * zh_CN: 传入宿主控制的随包启动 Worker 的绝对路径，不接受插件提供的路径。
 * zh_CN: 子进程环境为空，共享库必须在不依赖宿主环境变量的情况下解析。
 * zh_CN: 进程创建与延后回收由有容量上限的后台监督器处理。超时或取消时，调用可在任一阶段提前返回。
 * zh_CN: workerCleanup 可能为 pending_launch、pending_reap 或 signal_failed。
 * zh_CN: 不得让其他线程自动回收这些子进程；这是启动检查，不是通用沙箱。
 */
[[nodiscard]] core::domain::Result<void>
checkOfficialPluginStartup(const std::filesystem::path& trustedWorker, std::span<const std::byte> archive,
                           const std::optional<core::plugin::Ed25519PublicKey>& officialKey,
                           const core::domain::OperationContext&                operation);

}  // namespace toneferry::platform::quickjs
