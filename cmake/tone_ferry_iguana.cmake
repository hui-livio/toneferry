function(toneferry_find_iguana result)
    set(candidate "${TONEFERRY_VCPKG_PREFIX}/include")
    if(NOT EXISTS "${candidate}/iguana/json_reader.hpp")
        message(FATAL_ERROR "Missing vcpkg Iguana headers under ${candidate}. Install the repository manifest.")
    endif()
    # Use a fresh try_compile directory so a previous module cannot mask changed system headers.
    try_compile(compatible PROJECT IguanaProbe
        SOURCE_DIR "${CMAKE_CURRENT_FUNCTION_LIST_DIR}/iguana_probe"
        CMAKE_FLAGS "-DIGUANA_INCLUDE:PATH=${candidate}"
        NO_CACHE OUTPUT_VARIABLE log)
    if(NOT compatible)
        message(FATAL_ERROR "Incompatible vcpkg Iguana headers at ${candidate}\n${log}")
    endif()
    set(${result} "${candidate}" PARENT_SCOPE)
endfunction()
