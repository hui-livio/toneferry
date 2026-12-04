export module toneferry.core.domain;

import std;

export import :identity;
export import :service_error;
export import :media_variant;
export import :operation_context;

export namespace toneferry::core::domain {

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
