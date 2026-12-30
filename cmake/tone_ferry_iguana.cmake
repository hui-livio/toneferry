function(toneferry_find_iguana result)
    set(candidate "${TONEFERRY_VCPKG_PREFIX}/include")
    if(NOT EXISTS "${candidate}/iguana/json_reader.hpp")
        message(FATAL_ERROR "Missing vcpkg Iguana headers under ${candidate}. Install the repository manifest.")
    endif()
    # Use a fresh CMakeScratch build: the contents behind a stable system include path can change.
    set(plugin_dir "${CMAKE_CURRENT_FUNCTION_LIST_DIR}/../src/core/plugin")
    add_library(toneferry_iguana_candidate INTERFACE IMPORTED)
    target_include_directories(toneferry_iguana_candidate SYSTEM INTERFACE "${candidate}")
    set(CMAKE_TRY_COMPILE_TARGET_TYPE STATIC_LIBRARY)
    try_compile(iguana_compatible
        SOURCES_TYPE CXX_MODULE SOURCES "${plugin_dir}/detail/manifest_json_reader.cppm"
        SOURCES_TYPE NORMAL SOURCES "${plugin_dir}/src/manifest_json_reader.cpp"
        LINK_LIBRARIES toneferry_iguana_candidate
        CXX_STANDARD ${CMAKE_CXX_STANDARD} CXX_STANDARD_REQUIRED ON CXX_EXTENSIONS OFF
        NO_CACHE)
    if(iguana_compatible)
        set(${result} "${candidate}" PARENT_SCOPE)
        return()
    endif()
    message(FATAL_ERROR "Incompatible vcpkg Iguana headers at ${candidate}")
endfunction()
