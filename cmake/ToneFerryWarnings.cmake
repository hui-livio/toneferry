# Clang can use either command-line syntax. Check the frontend, not the target ABI.
# CMake 3.24 may leave the frontend variant empty for the Microsoft compiler itself.
set(TONEFERRY_CXX_MSVC_FRONTEND OFF)
if(CMAKE_CXX_COMPILER_ID STREQUAL "MSVC"
   OR CMAKE_CXX_COMPILER_FRONTEND_VARIANT STREQUAL "MSVC")
    set(TONEFERRY_CXX_MSVC_FRONTEND ON)
endif()

function(toneferry_enable_warnings target)
    if(NOT TARGET "${target}")
        message(FATAL_ERROR "Cannot configure warnings for unknown target: ${target}")
    endif()

    if(TONEFERRY_CXX_MSVC_FRONTEND)
        target_compile_options("${target}" PRIVATE /W4)
        if(TONEFERRY_ENABLE_WARNINGS_AS_ERRORS)
            target_compile_options("${target}" PRIVATE /WX)
        endif()
    else()
        target_compile_options("${target}" PRIVATE -Wall -Wextra -Wpedantic)
        if(TONEFERRY_ENABLE_WARNINGS_AS_ERRORS)
            target_compile_options("${target}" PRIVATE -Werror)
        endif()
    endif()
endfunction()
