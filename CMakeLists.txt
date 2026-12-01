cmake_minimum_required(VERSION 3.24)

project(toneferry VERSION 0.1.0 LANGUAGES CXX)

option(TONEFERRY_BUILD_TESTS "Build ToneFerry tests" ON)
option(TONEFERRY_ENABLE_SANITIZERS "Enable AddressSanitizer and UndefinedBehaviorSanitizer" OFF)
option(TONEFERRY_ENABLE_WARNINGS_AS_ERRORS "Treat compiler warnings as errors" ON)

set(CMAKE_CXX_STANDARD 23)
set(CMAKE_CXX_STANDARD_REQUIRED ON)
set(CMAKE_CXX_EXTENSIONS OFF)
set(CMAKE_EXPORT_COMPILE_COMMANDS ON)

list(APPEND CMAKE_MODULE_PATH "${CMAKE_CURRENT_SOURCE_DIR}/cmake")
include(ToneFerryWarnings)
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
    if(NOT CMAKE_CXX_COMPILER_ID MATCHES "GNU|Clang")
        message(FATAL_ERROR "TONEFERRY_ENABLE_SANITIZERS requires GCC or Clang")
    endif()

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

add_executable(toneferry_core_test_host
    tools/core_test_host/main.cpp
)
target_link_libraries(toneferry_core_test_host PRIVATE toneferry::core_domain)
toneferry_enable_warnings(toneferry_core_test_host)

if(TONEFERRY_BUILD_TESTS)
    enable_testing()

    add_test(NAME toneferry.core.host COMMAND toneferry_core_test_host)

    add_executable(toneferry_core_smoke_test
        tests/unit/core_smoke.cpp
    )
    target_link_libraries(toneferry_core_smoke_test PRIVATE toneferry::core_domain)
    toneferry_enable_warnings(toneferry_core_smoke_test)

    add_test(NAME toneferry.core.smoke COMMAND toneferry_core_smoke_test "${PROJECT_VERSION}")

    add_executable(toneferry_core_contracts_test tests/unit/core_contracts.cpp)
    target_link_libraries(toneferry_core_contracts_test PRIVATE toneferry::core_domain Threads::Threads)
    toneferry_enable_warnings(toneferry_core_contracts_test)

    add_test(NAME toneferry.core.contracts COMMAND toneferry_core_contracts_test)
endif()
