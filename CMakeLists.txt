cmake_minimum_required(VERSION 3.24)

project(toneferry VERSION 0.1.0 LANGUAGES CXX)

option(TONEFERRY_BUILD_TESTS "Build ToneFerry tests" ON)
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

add_library(toneferry_core_application STATIC src/core/application/src/composition_root.cpp)
add_library(toneferry::core_application ALIAS toneferry_core_application)
target_include_directories(toneferry_core_application
    PUBLIC "$<BUILD_INTERFACE:${CMAKE_CURRENT_SOURCE_DIR}/src/core/application/include>"
)
target_link_libraries(toneferry_core_application PUBLIC toneferry::core_audio)
toneferry_enable_warnings(toneferry_core_application)

add_executable(toneferry_core_test_host
    tools/core_test_host/main.cpp
)
target_link_libraries(toneferry_core_test_host PRIVATE toneferry::core_application)
toneferry_enable_warnings(toneferry_core_test_host)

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
        tests/support/mock_audio_output.cpp
    )
    target_include_directories(toneferry_tests PRIVATE tests/support src/core/audio/src)
    target_compile_definitions(toneferry_tests
        PRIVATE TONEFERRY_TEST_EXPECTED_VERSION="${PROJECT_VERSION}"
    )
    target_link_libraries(toneferry_tests PRIVATE
        toneferry::core_application
        Threads::Threads
        Catch2::Catch2WithMain
    )
    toneferry_enable_warnings(toneferry_tests)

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
    catch_discover_tests(toneferry_tests TEST_SPEC "~[offline-acceptance]" TEST_PREFIX "toneferry."
                        DISCOVERY_MODE PRE_TEST)
endif()
