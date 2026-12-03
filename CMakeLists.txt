cmake_minimum_required(VERSION 3.24)

project(toneferry VERSION 0.1.0 LANGUAGES CXX)

option(TONEFERRY_BUILD_TESTS "Build ToneFerry tests" ON)
option(TONEFERRY_BUILD_QUICKJS_ADAPTER "Build the opt-in QuickJS-NG official plugin startup adapter" OFF)
option(TONEFERRY_BUILD_SAMPLE_PREVIEW "Build the opt-in Qt/FFmpeg bundled sample preview" OFF)
option(TONEFERRY_REQUIRE_OFFLINE_ACCEPTANCE "Fail if FIRST-01 or LOCAL-01 is not wired" OFF)
option(TONEFERRY_ENABLE_SANITIZERS "Enable AddressSanitizer and UndefinedBehaviorSanitizer" OFF)
option(TONEFERRY_ENABLE_WARNINGS_AS_ERRORS "Treat compiler warnings as errors" ON)

if(TONEFERRY_REQUIRE_OFFLINE_ACCEPTANCE AND NOT TONEFERRY_BUILD_TESTS)
    message(FATAL_ERROR "TONEFERRY_REQUIRE_OFFLINE_ACCEPTANCE requires TONEFERRY_BUILD_TESTS=ON.")
endif()

set(CMAKE_CXX_STANDARD 23)
set(CMAKE_CXX_STANDARD_REQUIRED ON)
set(CMAKE_CXX_EXTENSIONS OFF)
set(CMAKE_EXPORT_COMPILE_COMMANDS ON)

list(APPEND CMAKE_MODULE_PATH "${CMAKE_CURRENT_SOURCE_DIR}/cmake")
include(ToneFerryWarnings)

if(TONEFERRY_ENABLE_SANITIZERS AND
   (TONEFERRY_CXX_MSVC_FRONTEND OR NOT CMAKE_CXX_COMPILER_ID MATCHES "^(GNU|Clang|AppleClang)$"))
    message(FATAL_ERROR
        "TONEFERRY_ENABLE_SANITIZERS enables combined ASan/UBSan with GNU-style GCC or Clang. "
        "MSVC-style drivers (including clang-cl) are not supported by this sanitizer configuration; "
        "use Debug/Release with -DTONEFERRY_ENABLE_SANITIZERS=OFF."
    )
endif()

include(ToneFerryUuidBackend)
find_package(Threads REQUIRED)

configure_file(
    src/core/domain/src/build_version.hpp.in
    generated/build_version.hpp
    @ONLY
)

add_library(toneferry_core_domain STATIC
    src/core/domain/src/build_info.cpp
    src/core/domain/src/identity.cpp
    src/core/domain/src/operation_context.cpp
)

add_library(toneferry::core_domain ALIAS toneferry_core_domain)

target_compile_features(toneferry_core_domain PUBLIC cxx_std_${CMAKE_CXX_STANDARD})
if(TONEFERRY_CXX_MSVC_FRONTEND)
    # Public C++ headers also contain UTF-8, so consumers need the same source encoding.
    target_compile_options(toneferry_core_domain PUBLIC "$<$<COMPILE_LANGUAGE:CXX>:/utf-8>")
endif()
target_include_directories(toneferry_core_domain
    PUBLIC
        "$<BUILD_INTERFACE:${CMAKE_CURRENT_SOURCE_DIR}/src/core/domain/include>"
        "$<INSTALL_INTERFACE:include>"
    PRIVATE
        "${CMAKE_CURRENT_BINARY_DIR}/generated"
)

target_link_libraries(toneferry_core_domain PRIVATE Threads::Threads)
toneferry_configure_uuid_backend(toneferry_core_domain)
toneferry_enable_warnings(toneferry_core_domain)

if(TONEFERRY_ENABLE_SANITIZERS)
    target_compile_options(toneferry_core_domain
        PUBLIC
            -fsanitize=address,undefined
            -fno-sanitize-recover=undefined
            -fno-omit-frame-pointer
    )
    target_link_options(toneferry_core_domain
        PUBLIC
            -fsanitize=address,undefined
    )
endif()

add_library(toneferry_core_audio STATIC src/core/audio/src/null_audio_output.cpp)
add_library(toneferry::core_audio ALIAS toneferry_core_audio)
target_include_directories(toneferry_core_audio
    PUBLIC "$<BUILD_INTERFACE:${CMAKE_CURRENT_SOURCE_DIR}/src/core/audio/include>"
)
target_link_libraries(toneferry_core_audio PUBLIC toneferry::core_domain)
toneferry_enable_warnings(toneferry_core_audio)

add_library(toneferry_core_application STATIC
    src/core/application/src/composition_root.cpp
    src/core/application/src/player_contract.cpp
)
add_library(toneferry::core_application ALIAS toneferry_core_application)
target_include_directories(toneferry_core_application
    PUBLIC "$<BUILD_INTERFACE:${CMAKE_CURRENT_SOURCE_DIR}/src/core/application/include>"
)
target_link_libraries(toneferry_core_application PUBLIC toneferry::core_audio)
toneferry_enable_warnings(toneferry_core_application)

find_package(PkgConfig REQUIRED)
pkg_check_modules(TONEFERRY_SODIUM REQUIRED IMPORTED_TARGET "libsodium>=1.0.14")
pkg_check_modules(TONEFERRY_ZIP REQUIRED IMPORTED_TARGET "libzip>=1.0")

include(ToneFerryIguana)
toneferry_find_iguana(toneferry_iguana_include)

add_library(toneferry_core_plugin STATIC
    src/core/plugin/src/local_media_host.cpp
    src/core/plugin/src/manifest_json.cpp
    src/core/plugin/src/manifest_json_reader.cpp
    src/core/plugin/src/official_plugin_load.cpp
    src/core/plugin/src/provider_manifest.cpp
    src/core/plugin/src/official_plugin_package.cpp
    src/core/plugin/src/zip_directory.cpp
)
add_library(toneferry::core_plugin ALIAS toneferry_core_plugin)
target_include_directories(toneferry_core_plugin
    PUBLIC "$<BUILD_INTERFACE:${CMAKE_CURRENT_SOURCE_DIR}/src/core/plugin/include>"
)
target_include_directories(toneferry_core_plugin SYSTEM PRIVATE "${toneferry_iguana_include}")
target_link_libraries(toneferry_core_plugin PUBLIC toneferry::core_audio
    PRIVATE PkgConfig::TONEFERRY_SODIUM PkgConfig::TONEFERRY_ZIP)
toneferry_enable_warnings(toneferry_core_plugin)

if(TONEFERRY_BUILD_QUICKJS_ADAPTER)
    if(NOT CMAKE_SYSTEM_NAME STREQUAL "Linux")
        message(FATAL_ERROR "The QuickJS startup adapter currently requires Linux.")
    endif()
    include(CheckCXXSymbolExists)
    check_cxx_symbol_exists(posix_spawn_file_actions_addclosefrom_np "spawn.h" TONEFERRY_HAVE_SPAWN_CLOSEFROM)
    if(NOT TONEFERRY_HAVE_SPAWN_CLOSEFROM)
        message(FATAL_ERROR "The QuickJS startup adapter requires posix_spawn_file_actions_addclosefrom_np (glibc 2.34+).")
    endif()
    find_package(qjs CONFIG REQUIRED)
    add_library(toneferry_quickjs_adapter STATIC
        src/platform/quickjs/src/official_plugin_startup.cpp
        src/platform/quickjs/src/startup_process.cpp
    )
    add_library(toneferry::quickjs_adapter ALIAS toneferry_quickjs_adapter)
    target_include_directories(toneferry_quickjs_adapter
        PUBLIC "$<BUILD_INTERFACE:${CMAKE_CURRENT_SOURCE_DIR}/src/platform/quickjs/include>"
    )
    target_link_libraries(toneferry_quickjs_adapter PUBLIC toneferry::core_plugin PRIVATE Threads::Threads)
    toneferry_enable_warnings(toneferry_quickjs_adapter)

    add_executable(toneferry_quickjs_startup_worker
        src/platform/quickjs/src/startup_worker.cpp
        src/platform/quickjs/src/startup_runtime.cpp
    )
    target_link_libraries(toneferry_quickjs_startup_worker PRIVATE toneferry::core_plugin qjs)
    toneferry_enable_warnings(toneferry_quickjs_startup_worker)
endif()

add_executable(toneferry_core_test_host
    tools/core_test_host/main.cpp
)
target_link_libraries(toneferry_core_test_host PRIVATE toneferry::core_application)
toneferry_enable_warnings(toneferry_core_test_host)

if(TONEFERRY_BUILD_SAMPLE_PREVIEW)
    pkg_check_modules(TONEFERRY_FFMPEG REQUIRED IMPORTED_TARGET
        "libavformat>=59.16.100" "libavcodec>=59.24.100" "libavutil>=57.24.100")
    find_package(Qt6 6.2 REQUIRED COMPONENTS Concurrent Multimedia Widgets)

    set(toneferry_sample_asset "${CMAKE_CURRENT_SOURCE_DIR}/assets/audio/sample.flac")
    add_library(toneferry_sample_decoder STATIC src/core/audio/src/sample_decoder.cpp)
    target_link_libraries(toneferry_sample_decoder PUBLIC toneferry::core_audio PRIVATE PkgConfig::TONEFERRY_FFMPEG)
    toneferry_enable_warnings(toneferry_sample_decoder)

    add_executable(toneferry_sample_preview
        src/platform/arch/src/sample_playback.cpp
        src/ui/desktop/src/sample_preview_main.cpp
    )
    target_include_directories(toneferry_sample_preview PRIVATE src/platform/arch/include)
    target_link_libraries(toneferry_sample_preview PRIVATE
        toneferry_sample_decoder Qt6::Concurrent Qt6::Multimedia Qt6::Widgets)
    qt_add_resources(toneferry_sample_preview toneferry_sample_asset
        PREFIX "/toneferry" BASE "${CMAKE_CURRENT_SOURCE_DIR}/assets/audio" FILES "${toneferry_sample_asset}")
    toneferry_enable_warnings(toneferry_sample_preview)
endif()

if(TONEFERRY_BUILD_TESTS)
    find_package(Catch2 3 CONFIG QUIET)
    if(NOT Catch2_FOUND OR NOT TARGET Catch2::Catch2WithMain)
        message(FATAL_ERROR
            "ToneFerry tests require Catch2 v3. Install the system catch2 package, "
            "provide Catch2_DIR, or configure with -DTONEFERRY_BUILD_TESTS=OFF."
        )
    endif()

    enable_testing()
    add_test(NAME toneferry.core.host COMMAND toneferry_core_test_host)

    add_executable(toneferry_tests
        tests/e2e/offline_playback_acceptance.cpp
        tests/unit/core_smoke.cpp
        tests/unit/composition_root.cpp
        tests/unit/core_contracts.cpp
        tests/unit/audio_output.cpp
        tests/unit/player_contract.cpp
        tests/unit/plugin_contract.cpp
        tests/unit/plugin_package.cpp
        tests/support/mock_audio_output.cpp
    )
    target_include_directories(toneferry_tests PRIVATE tests/support src/core/audio/src)
    target_compile_definitions(toneferry_tests
        PRIVATE TONEFERRY_TEST_EXPECTED_VERSION="${PROJECT_VERSION}"
    )
    target_link_libraries(toneferry_tests PRIVATE
        toneferry::core_application
        toneferry::core_plugin
        Threads::Threads
        Catch2::Catch2WithMain
        PkgConfig::TONEFERRY_SODIUM
        PkgConfig::TONEFERRY_ZIP
    )
    toneferry_enable_warnings(toneferry_tests)
    if(TONEFERRY_BUILD_SAMPLE_PREVIEW)
        target_sources(toneferry_tests PRIVATE tests/component/sample_decoder.cpp)
        target_compile_definitions(toneferry_tests PRIVATE "TONEFERRY_SAMPLE_ASSET=\"${toneferry_sample_asset}\"")
        target_link_libraries(toneferry_tests PRIVATE toneferry_sample_decoder)
        add_test(NAME toneferry.sample.embedded_resource COMMAND toneferry_sample_preview --check-sample)
        set_tests_properties(toneferry.sample.embedded_resource PROPERTIES TIMEOUT 15)
    endif()

    # Keep both required IDs visible even while their scenarios are only placeholders.
    add_test(NAME toneferry.FIRST-01 COMMAND toneferry_tests FIRST-01 --warn NoAssertions)
    add_test(NAME toneferry.LOCAL-01 COMMAND toneferry_tests LOCAL-01 --warn NoAssertions)
    if(TONEFERRY_REQUIRE_OFFLINE_ACCEPTANCE)
        # The nested CTest run must not overwrite the outer run's test logs.
        set(offline_acceptance_runner "${CMAKE_CURRENT_BINARY_DIR}/offline-acceptance-runner")
        file(GENERATE OUTPUT "${offline_acceptance_runner}/CTestTestfile.cmake"
            CONTENT "subdirs([==[${CMAKE_CURRENT_BINARY_DIR}]==])\n")
        add_test(NAME toneferry.offline-acceptance
            COMMAND "${CMAKE_COMMAND}"
                "-DCTEST_COMMAND=${CMAKE_CTEST_COMMAND}"
                "-DTEST_CONFIG=$<CONFIG>"
                -P "${CMAKE_CURRENT_SOURCE_DIR}/cmake/RunOfflineAcceptance.cmake"
            WORKING_DIRECTORY "${offline_acceptance_runner}")
    else()
        # Enable each case in development once it is wired; do not reinterpret Catch2 failures as skips.
        set_tests_properties(toneferry.FIRST-01 toneferry.LOCAL-01 PROPERTIES DISABLED TRUE)
    endif()

    include(Catch)
    if(TONEFERRY_BUILD_QUICKJS_ADAPTER)
        add_executable(toneferry_quickjs_blocking_worker_fixture
            src/platform/quickjs/src/startup_worker.cpp
            src/platform/quickjs/src/startup_runtime.cpp
            tests/support/quickjs_blocking_worker.cpp
        )
        target_link_libraries(toneferry_quickjs_blocking_worker_fixture PRIVATE toneferry::core_plugin qjs Threads::Threads)
        target_link_options(toneferry_quickjs_blocking_worker_fixture PRIVATE "LINKER:--wrap=JS_NewContext")
        toneferry_enable_warnings(toneferry_quickjs_blocking_worker_fixture)
        add_executable(toneferry_quickjs_tests tests/component/official_plugin_startup.cpp)
        target_include_directories(toneferry_quickjs_tests PRIVATE tests/support)
        target_link_libraries(toneferry_quickjs_tests PRIVATE
            toneferry::quickjs_adapter Threads::Threads Catch2::Catch2WithMain PkgConfig::TONEFERRY_SODIUM
            PkgConfig::TONEFERRY_ZIP)
        add_dependencies(toneferry_quickjs_tests toneferry_quickjs_startup_worker toneferry_quickjs_blocking_worker_fixture)
        target_link_options(toneferry_quickjs_tests PRIVATE "LINKER:--wrap=kill" "LINKER:--wrap=posix_spawn")
        target_compile_definitions(toneferry_quickjs_tests PRIVATE
            "TONEFERRY_QUICKJS_STARTUP_WORKER=\"$<TARGET_FILE:toneferry_quickjs_startup_worker>\""
            "TONEFERRY_QUICKJS_BLOCKING_WORKER_FIXTURE=\"$<TARGET_FILE:toneferry_quickjs_blocking_worker_fixture>\"")
        toneferry_enable_warnings(toneferry_quickjs_tests)
        catch_discover_tests(toneferry_quickjs_tests TEST_PREFIX "toneferry.quickjs." DISCOVERY_MODE PRE_TEST
                            PROPERTIES TIMEOUT 15)
    endif()
    catch_discover_tests(toneferry_tests TEST_SPEC "~[offline-acceptance]" TEST_PREFIX "toneferry."
                        DISCOVERY_MODE PRE_TEST)
endif()

option(TONEFERRY_EXPORT_DEPENDENCY_AUDIT "Export link metadata for the Core dependency check" OFF)
if(TONEFERRY_EXPORT_DEPENDENCY_AUDIT)
    include(ToneFerryDependencyAudit)
    toneferry_export_dependency_metadata()
endif()
