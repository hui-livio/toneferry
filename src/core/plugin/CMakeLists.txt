if(NOT WIN32)
    # The package fixtures in tests also link these two imported targets.
    toneferry_require_modules(TONEFERRY_SODIUM libsodium GLOBAL "libsodium>=1.0.14")
    toneferry_require_modules(TONEFERRY_ZIP libzip GLOBAL "libzip>=1.0")
endif()
include(tone_ferry_iguana)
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
target_sources(toneferry_core_plugin
    PUBLIC FILE_SET CXX_MODULES FILES plugin.cppm local_media_host.cppm provider_manifest.cppm
        official_plugin_package.cppm official_plugin_load.cppm provider_registry.cppm
    PRIVATE FILE_SET internal_modules TYPE CXX_MODULES FILES
        detail/bundle_path.cppm detail/manifest_json_reader.cppm detail/zip_directory.cppm)
add_library(toneferry::core_plugin ALIAS toneferry_core_plugin)
target_include_directories(toneferry_core_plugin SYSTEM PRIVATE "${toneferry_iguana_include}")
target_link_libraries(toneferry_core_plugin PUBLIC toneferry::core_audio
    PRIVATE PkgConfig::TONEFERRY_SODIUM PkgConfig::TONEFERRY_ZIP)
toneferry_enable_warnings(toneferry_core_plugin)
