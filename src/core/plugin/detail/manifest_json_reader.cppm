module;

#include <iguana/json_reader.hpp>

export module ToneFerry.Core.Plugin.Detail.ManifestReader;

import std;

export namespace tone_ferry::core::plugin
{

/**
 * @brief Stores JSON object members in key order.
 * zh_CN: 规范化时按键顺序遍历对象成员。
 */
static_assert(std::same_as<iguana::jobject, std::map<std::string, iguana::jvalue>>);

/**
 * @brief Reads a single v1 Manifest document.
 * zh_CN: 只读取一个 v1 Manifest 文档，并保留原始输入中实际存在的字段。
 */
std::optional<iguana::jvalue> read_manifest_document(std::string_view input);

/** en: Parse a storage value for structural inspection only; numeric values are placeholders, not persisted data.
 * zh_CN: 解析存储值仅用于结构检查；数字值为占位符，不能作为持久化数据。 */
[[nodiscard]] std::optional<iguana::jvalue> read_storage_document(std::string_view input);

} /* namespace tone_ferry::core::plugin */
