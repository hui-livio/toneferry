export module ToneFerry.Core.Plugin;

import std;

export import :ProviderManifest;
export import :ProviderRegistry;
export import :LocalMediaHost;
export import :OfficialPluginPackage;
export import :OfficialPluginLoad;

export namespace tone_ferry::core::plugin
{
/** en: Inspect one borrowed UTF-8 JSON value without changing its bytes. Reject malformed JSON, duplicate
 * members, nesting beyond 64 containers, and credential-tagged objects at any depth.
 * zh_CN: 检查单个借用的 UTF-8 JSON 值且不改变字节；拒绝语法错误、重复成员、超过 64 层的容器及任意深度的凭据标签对象。 */
[[nodiscard]] bool storage_json_allowed(std::string_view json);
}  // namespace tone_ferry::core::plugin
