function(toneferry_find_iguana result)
    set(bundled "${CMAKE_CURRENT_FUNCTION_LIST_DIR}/../third_party/iguana")
    cmake_path(NORMAL_PATH bundled)
    set(TONEFERRY_IGUANA_INCLUDE_DIR "" CACHE PATH "Optional include root for compatible Iguana headers")
    if(TONEFERRY_IGUANA_INCLUDE_DIR AND EXISTS "${TONEFERRY_IGUANA_INCLUDE_DIR}/iguana/json_reader.hpp")
        set(candidate "${TONEFERRY_IGUANA_INCLUDE_DIR}")
    else()
        # Package upgrades can move or remove an include root between configurations.
        find_path(toneferry_detected_iguana NAMES iguana/json_reader.hpp NO_CACHE)
        set(candidate "${toneferry_detected_iguana}")
    endif()

    if(candidate AND NOT candidate STREQUAL bundled)
        # Use a fresh CMakeScratch build: the contents behind a stable system include path can change.
        set(plugin_dir "${CMAKE_CURRENT_FUNCTION_LIST_DIR}/../src/core/plugin")
        add_library(toneferry_iguana_candidate INTERFACE IMPORTED)
        target_include_directories(toneferry_iguana_candidate SYSTEM INTERFACE "${candidate}")
        set(CMAKE_TRY_COMPILE_TARGET_TYPE STATIC_LIBRARY)
        try_compile(iguana_compatible
            SOURCES_TYPE CXX_MODULE SOURCE_FROM_FILE manifest_json_reader.cppm "${plugin_dir}/detail/manifest_json_reader.cppm"
            SOURCES_TYPE NORMAL SOURCES "${plugin_dir}/src/manifest_json_reader.cpp"
            LINK_LIBRARIES toneferry_iguana_candidate
            CXX_STANDARD ${CMAKE_CXX_STANDARD} CXX_STANDARD_REQUIRED ON CXX_EXTENSIONS OFF
            NO_CACHE)
        if(iguana_compatible)
            set(${result} "${candidate}" PARENT_SCOPE)
            return()
        endif()
        message(STATUS "Iguana headers at ${candidate} are incompatible; trying the pinned submodule")
    endif()

    if(NOT EXISTS "${bundled}/iguana/json_reader.hpp")
        message(FATAL_ERROR "Compatible Iguana headers are required. Run git submodule update --init third_party/iguana "
            "or set TONEFERRY_IGUANA_INCLUDE_DIR to a compatible include root.\n"
            "Or install all Arch build dependencies: ./scripts/install_arch_deps.sh")
    endif()
    set(${result} "${bundled}" PARENT_SCOPE)
endfunction()
