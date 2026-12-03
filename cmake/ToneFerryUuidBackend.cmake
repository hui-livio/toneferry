set(TONEFERRY_UUID_BACKEND "auto" CACHE STRING "UUID backend (auto, libuuid, custom)")
set_property(CACHE TONEFERRY_UUID_BACKEND PROPERTY STRINGS auto libuuid custom)
set(TONEFERRY_UUID_BACKEND_SOURCE "" CACHE FILEPATH "C++ source implementing the custom UUID backend")

function(toneferry_configure_uuid_backend target)
    set(backend "${TONEFERRY_UUID_BACKEND}")
    if(backend STREQUAL "auto")
        if(CMAKE_SYSTEM_NAME STREQUAL "Linux")
            set(backend "libuuid")
        else()
            message(FATAL_ERROR
                "No default UUID backend for ${CMAKE_SYSTEM_NAME}. Configure with "
                "-DTONEFERRY_UUID_BACKEND=custom and -DTONEFERRY_UUID_BACKEND_SOURCE=<source.cpp>."
            )
        endif()
    endif()

    set(core_source_dir "${CMAKE_CURRENT_FUNCTION_LIST_DIR}/../src/core/domain/src")

    if(backend STREQUAL "libuuid")
        find_package(PkgConfig REQUIRED)
        pkg_check_modules(TONEFERRY_UUID QUIET IMPORTED_TARGET "uuid>=2.41")
        if(NOT TARGET PkgConfig::TONEFERRY_UUID)
            message(FATAL_ERROR
                "ToneFerry requires system libuuid >= 2.41 for UUID v7. "
                "Install util-linux-libs on Arch Linux or uuid-dev on Ubuntu 26.04 or newer."
            )
        endif()
        target_sources("${target}" PRIVATE "${core_source_dir}/uuid/libuuid_backend.cpp")
        target_link_libraries("${target}" PRIVATE PkgConfig::TONEFERRY_UUID)
    elseif(backend STREQUAL "custom")
        if(NOT TONEFERRY_UUID_BACKEND_SOURCE)
            message(FATAL_ERROR "The custom UUID backend requires TONEFERRY_UUID_BACKEND_SOURCE.")
        endif()
        get_filename_component(backend_source "${TONEFERRY_UUID_BACKEND_SOURCE}" ABSOLUTE
                               BASE_DIR "${CMAKE_CURRENT_SOURCE_DIR}")
        if(NOT EXISTS "${backend_source}" OR IS_DIRECTORY "${backend_source}")
            message(FATAL_ERROR "Custom UUID backend source does not exist: ${backend_source}")
        endif()
        # Keep legacy custom sources that include "uuid/uuid_backend.hpp" working.
        target_include_directories("${target}" PRIVATE
            "${CMAKE_CURRENT_FUNCTION_LIST_DIR}/../include/toneferry/core/domain/detail")
        target_sources("${target}" PRIVATE "${backend_source}")
    else()
        message(FATAL_ERROR "Unknown UUID backend '${backend}'. Expected auto, libuuid, or custom.")
    endif()

    message(STATUS "ToneFerry UUID backend: ${backend}")
endfunction()
