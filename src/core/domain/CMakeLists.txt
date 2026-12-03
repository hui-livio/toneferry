include(ToneFerryUuidBackend)

configure_file(
    "${PROJECT_SOURCE_DIR}/include/toneferry/core/domain/detail/build_version.hpp.in"
    "${PROJECT_BINARY_DIR}/generated/toneferry/core/domain/detail/build_version.hpp"
    @ONLY
)

add_library(toneferry_core_domain STATIC
    src/build_info.cpp
    src/identity.cpp
    src/operation_context.cpp
)

add_library(toneferry::core_domain ALIAS toneferry_core_domain)

target_compile_features(toneferry_core_domain PUBLIC cxx_std_${CMAKE_CXX_STANDARD})
if(TONEFERRY_CXX_MSVC_FRONTEND)
    # Public C++ headers also contain UTF-8, so consumers need the same source encoding.
    target_compile_options(toneferry_core_domain PUBLIC "$<$<COMPILE_LANGUAGE:CXX>:/utf-8>")
endif()
target_include_directories(toneferry_core_domain
    PUBLIC
        "$<BUILD_INTERFACE:${PROJECT_SOURCE_DIR}/include>"
        "$<INSTALL_INTERFACE:include>"
    PRIVATE
        "${PROJECT_BINARY_DIR}/generated"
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
