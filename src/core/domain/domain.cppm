export module ToneFerry.Core.Domain;

import std;

export import :Identity;
export import :ServiceError;
export import :MediaVariant;
export import :OperationContext;

export namespace tone_ferry::core::domain {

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

} /* namespace tone_ferry::core::domain */
