set(manifest_source "${PROJECT_SOURCE_DIR}/plugins/local_file/manifest.json.in")
set_property(DIRECTORY APPEND PROPERTY CMAKE_CONFIGURE_DEPENDS "${manifest_source}")
file(READ "${manifest_source}" manifest_template)
set(SIGNER_KEY_ID "toneferry.test")
string(CONFIGURE "${manifest_template}" search_manifest @ONLY)
string(REPLACE [=[,"search"]=] "" test_manifest "${search_manifest}")
string(REPLACE [=["1.1"]=] [=["1.0"]=] test_manifest "${test_manifest}")
string(REPLACE [=["1.1.0"]=] [=["1.0.0"]=] test_manifest "${test_manifest}")
string(REGEX REPLACE ",[ \t\r\n]*\"lyrics\"" "" legacy_manifest "${test_manifest}")
if(legacy_manifest STREQUAL test_manifest)
    message(FATAL_ERROR "Expected the local manifest to declare lyrics after the required capabilities")
endif()
configure_file(local_manifest.cppm.in local_manifest.cppm @ONLY)

add_library(toneferry_test_support STATIC mock_audio_output.cpp official_plugin_fixture.cpp)
target_sources(toneferry_test_support PUBLIC FILE_SET CXX_MODULES
    BASE_DIRS "${CMAKE_CURRENT_SOURCE_DIR}" "${CMAKE_CURRENT_BINARY_DIR}"
    FILES "${CMAKE_CURRENT_BINARY_DIR}/local_manifest.cppm"
    domain_probe.cppm mock_audio_output.cppm official_plugin_fixture.cppm
    player_clock_sample.cppm virtual_clock.cppm)
target_link_libraries(toneferry_test_support PUBLIC toneferry_memory_stream_fixture toneferry::core_application toneferry::core_plugin
    Catch2::Catch2 PkgConfig::TONEFERRY_SODIUM PkgConfig::TONEFERRY_ZIP)
toneferry_enable_warnings(toneferry_test_support)

if(TONEFERRY_BUILD_QUICKJS_ADAPTER)
    add_executable(toneferry_quickjs_blocking_worker_fixture quickjs_blocking_worker.cpp)
    target_link_libraries(toneferry_quickjs_blocking_worker_fixture PRIVATE toneferry_quickjs_worker_main Threads::Threads)
    target_link_options(toneferry_quickjs_blocking_worker_fixture PRIVATE "LINKER:--wrap=JS_NewContext")
    toneferry_enable_warnings(toneferry_quickjs_blocking_worker_fixture)
endif()

# Only the isolated acceptance build can explicitly request a test-signed archive.
if(TONEFERRY_REQUIRE_OFFLINE_ACCEPTANCE AND TONEFERRY_BUILD_DESKTOP)
    add_executable(toneferry_offline_fixture EXCLUDE_FROM_ALL offline_fixture.cpp)
    target_link_libraries(toneferry_offline_fixture PRIVATE toneferry_test_support Catch2::Catch2WithMain)
    target_compile_definitions(toneferry_offline_fixture PRIVATE
        TONE_FERRY_FIXTURE_SOURCE="${PROJECT_SOURCE_DIR}/plugins/local_file/index.js"
        TONE_FERRY_FIXTURE_DIRECTORY="${CMAKE_CURRENT_BINARY_DIR}")
    toneferry_enable_warnings(toneferry_offline_fixture)
endif()
