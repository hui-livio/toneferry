function(toneferry_missing_dependency requirement packages)
    message(FATAL_ERROR "${requirement}\n"
        "On Arch Linux run:\n  sudo pacman -S --needed ${packages}\n"
        "Or install all build dependencies: ./scripts/install_arch_deps.sh")
endfunction()

# Keep imported targets and package variables in the requesting directory.
macro(toneferry_require_package name packages)
    find_package(${name} ${ARGN} QUIET)
    if(NOT ${name}_FOUND)
        string(JOIN " " requirement "${name}" ${ARGN})
        toneferry_missing_dependency("Missing or incompatible: ${requirement}. ${${name}_NOT_FOUND_MESSAGE}" "${packages}")
    endif()
endmacro()

macro(toneferry_require_modules prefix packages)
    # FindPkgConfig caches both the successful probe and resolved library paths across configurations.
    unset(${prefix}_FOUND CACHE)
    foreach(library IN LISTS ${prefix}_LIBRARIES)
        unset(pkgcfg_lib_${prefix}_${library} CACHE)
    endforeach()
    pkg_check_modules(${prefix} QUIET IMPORTED_TARGET ${ARGN})
    if(NOT ${prefix}_FOUND)
        set(modules ${ARGN})
        list(REMOVE_ITEM modules GLOBAL)
        string(JOIN " " requirement ${modules})
        toneferry_missing_dependency("Missing or incompatible pkg-config modules: ${requirement}" "${packages}")
    endif()
endmacro()
