#include <cstdint>
#include <iguana/json_reader.hpp>
#include <iostream>
#include <stdexcept>
#include <string>
#include <string_view>
#include <variant>

namespace
{

struct RuntimeDto
{
    std::string name;
    std::string version;
};

YLT_REFL(RuntimeDto, name, version);

struct ManifestDto
{
    std::uint32_t manifestVersion = 0;
    RuntimeDto    runtime;
};

YLT_REFL(ManifestDto, manifestVersion, runtime);

constexpr std::string_view kValidManifest =
    R"({"manifestVersion":1,"runtime":{"name":"quickjs-ng","version":"0.18.0"}})";
constexpr std::string_view kIntegerField = R"("manifestVersion":1)";

bool maps_nested_object()
{
    ManifestDto dto;
    iguana::from_json(dto, kValidManifest);
    return dto.manifestVersion == 1 && dto.runtime.name == "quickjs-ng" && dto.runtime.version == "0.18.0";
}

bool accepts_typed(std::string_view input)
{
    try
    {
        ManifestDto dto;
        iguana::from_json(dto, input);
        return true;
    }
    catch (const std::runtime_error&)
    {
        return false;
    }
}

bool dom_treats_decimal_as_integer()
{
    iguana::jvalue node;
    auto           decimal = std::string{kValidManifest};
    decimal.replace(decimal.find(kIntegerField), kIntegerField.size(), R"("manifestVersion":1.0)");
    iguana::parse(node, std::string_view{decimal});
    return std::holds_alternative<int>(std::get<iguana::jobject>(node).at("manifestVersion"));
}

}  // namespace

int main()
{
    const bool maps           = maps_nested_object();
    auto       duplicateInput = std::string{kValidManifest};
    duplicateInput.insert(1, std::string{kIntegerField} + ',');
    const bool duplicate = accepts_typed(duplicateInput);
    const bool trailing  = accepts_typed(std::string{kValidManifest} + " {}");
    const bool decimal   = dom_treats_decimal_as_integer();
    std::cout << std::boolalpha << "maps nested DTO: " << maps << '\n'
              << "typed parser accepts duplicate fields: " << duplicate << '\n'
              << "typed parser accepts trailing JSON: " << trailing << '\n'
              << "default DOM treats 1.0 as integer: " << decimal << '\n';
    if (!maps || duplicate || trailing || decimal)
    {
        std::cout << "Not a drop-in replacement for the signed Manifest parser.\n";
        return 1;
    }
    std::cout << "Basic checks passed; full schema and JCS equivalence still require testing.\n";
    return 0;
}
