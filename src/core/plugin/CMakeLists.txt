# The package fixtures in tests also link these two imported targets.
find_package(PkgConfig REQUIRED)
pkg_check_modules(TONEFERRY_SODIUM REQUIRED IMPORTED_TARGET GLOBAL "libsodium>=1.0.14")
pkg_check_modules(TONEFERRY_ZIP REQUIRED IMPORTED_TARGET GLOBAL "libzip>=1.0")

include(ToneFerryIguana)
toneferry_find_iguana(toneferry_iguana_include)

add_library(toneferry_core_plugin STATIC
    src/local_media_host.cpp
    src/manifest_json.cpp
    src/manifest_json_reader.cpp
    src/official_plugin_load.cpp
    src/provider_manifest.cpp
    src/official_plugin_package.cpp
    src/zip_directory.cpp
)
add_library(toneferry::core_plugin ALIAS toneferry_core_plugin)
target_include_directories(toneferry_core_plugin SYSTEM PRIVATE "${toneferry_iguana_include}")
target_link_libraries(toneferry_core_plugin PUBLIC toneferry::core_audio
    PRIVATE PkgConfig::TONEFERRY_SODIUM PkgConfig::TONEFERRY_ZIP)
toneferry_enable_warnings(toneferry_core_plugin)
