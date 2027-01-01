enable_language(RC)
set(windows_assets "${PROJECT_SOURCE_DIR}/packaging/windows")
configure_file("${windows_assets}/app.rc.in" "${PROJECT_BINARY_DIR}/app.rc" @ONLY)
foreach(app IN ITEMS toneferry_desktop toneferry_sample_preview)
    if(NOT TARGET ${app})
        continue()
    endif()
    set_property(TARGET ${app} PROPERTY WIN32_EXECUTABLE TRUE)
    target_sources(${app} PRIVATE "${PROJECT_BINARY_DIR}/app.rc")
endforeach()

if(NOT VCPKG_TARGET_TRIPLET STREQUAL "x64-windows" OR NOT CMAKE_BUILD_TYPE STREQUAL "Release")
    return()
endif()

install(TARGETS toneferry_desktop
    RUNTIME DESTINATION . COMPONENT ToneFerryDesktop)
install(FILES LICENSE assets/NOTICE assets/release_assets.json assets/branding/toneferry.ico
    "${windows_assets}/README.txt" DESTINATION . COMPONENT ToneFerryDesktop)
foreach(port IN ITEMS boost-uuid iguana frozen ormpp)
    install(FILES "${TONEFERRY_VCPKG_PREFIX}/share/${port}/copyright"
        DESTINATION "licenses/${port}" COMPONENT ToneFerryDesktop)
endforeach()

get_filename_component(qt_root "${Qt6_DIR}/../../.." ABSOLUTE)
file(TO_CMAKE_PATH "$ENV{VCToolsRedistDir}" redist)
configure_file("${windows_assets}/deploy.cmake.in" "${PROJECT_BINARY_DIR}/deploy.cmake" @ONLY)
install(SCRIPT "${PROJECT_BINARY_DIR}/deploy.cmake" COMPONENT ToneFerryDesktop)

find_program(TONEFERRY_ISCC ISCC HINTS "$ENV{LOCALAPPDATA}/Programs/Inno Setup 6"
    "C:/Program Files (x86)/Inno Setup 6")
get_filename_component(llvm_bin "${CMAKE_CXX_COMPILER}" DIRECTORY)
find_program(TONEFERRY_READOBJ llvm-readobj HINTS "${llvm_bin}")
find_package(Python3 QUIET COMPONENTS Interpreter)
add_library(toneferry_msi_language MODULE EXCLUDE_FROM_ALL "${windows_assets}/msi_language.cpp")
if(TONEFERRY_BUILD_TESTS)
    set_property(TARGET toneferry_msi_language PROPERTY EXCLUDE_FROM_ALL FALSE)
endif()
target_link_libraries(toneferry_msi_language PRIVATE msi)
set_target_properties(toneferry_msi_language PROPERTIES MSVC_RUNTIME_LIBRARY MultiThreaded)
foreach(target IN ITEMS toneferry_portable toneferry_windows_package)
    set(language_helper "")
    if(target STREQUAL "toneferry_windows_package")
        set(language_helper "$<TARGET_FILE:toneferry_msi_language>")
    endif()
    add_custom_target(${target}
        COMMAND "${Python3_EXECUTABLE}" "${windows_assets}/package.py"
            "${CMAKE_COMMAND}" "${PROJECT_BINARY_DIR}" "${PROJECT_VERSION}" "${TONEFERRY_READOBJ}"
            "${target}" "${TONEFERRY_ISCC}" "${language_helper}"
        DEPENDS toneferry_desktop VERBATIM USES_TERMINAL)
endforeach()
