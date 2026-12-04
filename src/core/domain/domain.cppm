module;

#include "toneferry/core/domain/service_error.hpp"

export module toneferry.core.domain;

import std;

export namespace toneferry::core::domain {

/* Until the remaining Domain headers migrate, both kinds of consumer must use the same types. */
using ::toneferry::core::domain::ErrorCode;
using ::toneferry::core::domain::Result;
using ::toneferry::core::domain::ServiceError;
using ::toneferry::core::domain::TrackId;
using ::toneferry::core::domain::Uuid;

/**
 * @brief Returns the configured project name.
 * zh_CN: 返回项目名称；视图在整个进程生命周期内有效。
 */
[[nodiscard]] std::string_view project_name() noexcept;
/**
 * @brief Returns the configure-time project version.
 * zh_CN: 返回配置时由 CMake 注入的版本，不读取运行时文件。
 */
[[nodiscard]] std::string_view project_version() noexcept;

} /* namespace toneferry::core::domain */
