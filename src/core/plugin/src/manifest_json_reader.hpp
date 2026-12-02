#pragma once

#include <concepts>
#include <iguana/json_reader.hpp>
#include <map>
#include <optional>
#include <string_view>

namespace toneferry::core::plugin {

// Canonicalization iterates members in key order.
static_assert(std::same_as<iguana::jobject, std::map<std::string, iguana::jvalue>>);

// Reads exactly one v1 Manifest document, retaining the fields present on the wire.
std::optional<iguana::jvalue> readManifestDocument(std::string_view input);

}  // namespace toneferry::core::plugin
