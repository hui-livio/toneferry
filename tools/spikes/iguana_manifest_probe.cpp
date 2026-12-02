#include <cstdint>
#include <iguana/json_reader.hpp>
#include <iostream>
#include <stdexcept>
#include <string>
#include <string_view>
#include <variant>

namespace {

struct RuntimeDto {
    std::string name;
    std::string version;
};
YLT_REFL(RuntimeDto, name, version);

struct ManifestDto {
    std::uint32_t manifestVersion = 0;
    RuntimeDto    runtime;
};
YLT_REFL(ManifestDto, manifestVersion, runtime);

constexpr std::string_view validManifest =
    R"({"manifestVersion":1,"runtime":{"name":"quickjs-ng","version":"0.18.0"}})";
constexpr std::string_view integerField = R"("manifestVersion":1)";

bool mapsNestedObject() {
    ManifestDto dto;
    iguana::from_json(dto, validManifest);
    return dto.manifestVersion == 1 && dto.runtime.name == "quickjs-ng" && dto.runtime.version == "0.18.0";
}

bool acceptsTyped(std::string_view input) {
    try {
        ManifestDto dto;
        iguana::from_json(dto, input);
        return true;
    } catch (const std::runtime_error&) {
        return false;
    }
}

bool domTreatsDecimalAsInteger() {
    iguana::jvalue node;
    auto           decimal = std::string{validManifest};
    decimal.replace(decimal.find(integerField), integerField.size(), R"("manifestVersion":1.0)");
    iguana::parse(node, std::string_view{decimal});
    return std::holds_alternative<int>(std::get<iguana::jobject>(node).at("manifestVersion"));
}

}  // namespace

int main() {
    const bool maps           = mapsNestedObject();
    auto       duplicateInput = std::string{validManifest};
    duplicateInput.insert(1, std::string{integerField} + ',');
    const bool duplicate = acceptsTyped(duplicateInput);
    const bool trailing  = acceptsTyped(std::string{validManifest} + " {}");
    const bool decimal   = domTreatsDecimalAsInteger();
    std::cout << std::boolalpha << "maps nested DTO: " << maps << '\n'
              << "typed parser accepts duplicate fields: " << duplicate << '\n'
              << "typed parser accepts trailing JSON: " << trailing << '\n'
              << "default DOM treats 1.0 as integer: " << decimal << '\n';
    if (!maps || duplicate || trailing || decimal) {
        std::cout << "Not a drop-in replacement for the signed Manifest parser.\n";
        return 1;
    }
    std::cout << "Basic checks passed; full schema and JCS equivalence still require testing.\n";
    return 0;
}
