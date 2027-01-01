find_package(Catch2 3 CONFIG QUIET)
if(NOT Catch2_FOUND OR NOT TARGET Catch2::Catch2WithMain)
    toneferry_missing_dependency("ToneFerry tests require Catch2 v3. Alternatively set -DTONEFERRY_BUILD_TESTS=OFF." catch2)
endif()
include(Catch)
if(EXISTS "/etc/arch-release")
    add_test(NAME toneferry.architecture.install_arch_deps
             COMMAND bash "${CMAKE_CURRENT_SOURCE_DIR}/architecture/test_install_arch_deps.sh")
endif()

if(CMAKE_CXX_COMPILER_ID STREQUAL "Clang" AND CMAKE_CXX_COMPILER_VERSION VERSION_GREATER_EQUAL 22
   AND CMAKE_CXX_COMPILER_VERSION VERSION_LESS 23)
    # Catch2 3.7 expands __COUNTER__ under Clang 22's C2y extension warning.
    add_compile_definitions(CATCH_CONFIG_NO_COUNTER)
endif()

add_subdirectory(support)

add_executable(toneferry_tests)
target_compile_definitions(toneferry_tests PRIVATE TONE_FERRY_TEST_EXPECTED_VERSION="${PROJECT_VERSION}")
target_link_libraries(toneferry_tests PRIVATE toneferry_test_support toneferry::core_application toneferry::ui_presentation
    Threads::Threads Catch2::Catch2WithMain)
toneferry_enable_warnings(toneferry_tests)

add_subdirectory(unit)
add_subdirectory(component)
add_subdirectory(e2e)

add_test(NAME toneferry.core.host COMMAND toneferry_core_test_host)
find_package(Python3 QUIET COMPONENTS Interpreter)
if(Python3_Interpreter_FOUND)
    if(WIN32)
        if(TARGET toneferry_msi_language)
            add_test(NAME toneferry.architecture.windows_msi
                COMMAND "${Python3_EXECUTABLE}" -B
                    "${CMAKE_CURRENT_SOURCE_DIR}/architecture/test_windows_msi.py"
                    "${CMAKE_COMMAND}" "$<TARGET_FILE:toneferry_msi_language>")
            set_tests_properties(toneferry.architecture.windows_msi PROPERTIES TIMEOUT 420)
        endif()
        add_test(NAME toneferry.architecture.windows_package
            COMMAND "${Python3_EXECUTABLE}" -B
                "${CMAKE_CURRENT_SOURCE_DIR}/architecture/test_windows_package.py")
        if(TONEFERRY_ISCC)
            add_test(NAME toneferry.architecture.windows_upgrade
                COMMAND "${Python3_EXECUTABLE}" -B
                    "${CMAKE_CURRENT_SOURCE_DIR}/architecture/test_windows_upgrade.py" "${TONEFERRY_ISCC}")
            set_tests_properties(toneferry.architecture.windows_upgrade PROPERTIES TIMEOUT 90)
        endif()
        add_test(NAME toneferry.architecture.iguana_probe
            COMMAND "${CMAKE_COMMAND}" -E env "TONEFERRY_VCPKG_PREFIX=${TONEFERRY_VCPKG_PREFIX}"
                "CXX=${CMAKE_CXX_COMPILER}" "${Python3_EXECUTABLE}" -B
                "${CMAKE_CURRENT_SOURCE_DIR}/architecture/test_iguana_probe.py")
    endif()
    if(CMAKE_SYSTEM_NAME STREQUAL "Linux" AND NOT CMAKE_CROSSCOMPILING)
        add_test(NAME toneferry.architecture.t10_reports COMMAND "${Python3_EXECUTABLE}" -B
                 "${CMAKE_CURRENT_SOURCE_DIR}/architecture/test_t10_reports.py")
        add_test(NAME toneferry.architecture.pipewire_route COMMAND "${Python3_EXECUTABLE}" -B
                 "${CMAKE_CURRENT_SOURCE_DIR}/architecture/test_pipewire_route.py")
        add_test(NAME toneferry.architecture.audio_dataset COMMAND "${Python3_EXECUTABLE}" -B
                 "${CMAKE_CURRENT_SOURCE_DIR}/architecture/test_audio_dataset.py")
    endif()
    if(CMAKE_SYSTEM_NAME STREQUAL "Linux" AND NOT CMAKE_CROSSCOMPILING AND TONEFERRY_BUILD_QUICKJS_ADAPTER)
        add_test(NAME toneferry.architecture.dependency_reconfigure
                 COMMAND "${Python3_EXECUTABLE}" "${CMAKE_CURRENT_SOURCE_DIR}/architecture/test_dependency_reconfigure.py")
        set_tests_properties(toneferry.architecture.dependency_reconfigure PROPERTIES ENVIRONMENT "CXX=${CMAKE_CXX_COMPILER}")
    endif()
    if(TONEFERRY_ENABLE_CPACK AND DEFINED CPACK_PACKAGE_FILE_NAME)
        add_test(NAME toneferry.desktop.cpack_archives COMMAND "${Python3_EXECUTABLE}"
                 "${CMAKE_CURRENT_SOURCE_DIR}/e2e/cpack_archives.py" "${CMAKE_COMMAND}" "${CMAKE_CPACK_COMMAND}"
                 "${PROJECT_BINARY_DIR}" "$<CONFIG>" "${CPACK_PACKAGE_FILE_NAME}")
        set_tests_properties(toneferry.desktop.cpack_archives PROPERTIES TIMEOUT 120 RESOURCE_LOCK desktop_install)
    endif()
    add_test(NAME toneferry.architecture.release_assets COMMAND "${Python3_EXECUTABLE}"
             "${CMAKE_CURRENT_SOURCE_DIR}/architecture/test_release_assets.py")
    add_test(NAME toneferry.architecture.module_layout COMMAND "${Python3_EXECUTABLE}"
             "${CMAKE_CURRENT_SOURCE_DIR}/architecture/test_module_layout.py")
    add_test(NAME toneferry.architecture.playback_comments COMMAND "${Python3_EXECUTABLE}"
             "${CMAKE_CURRENT_SOURCE_DIR}/architecture/test_playback_comments.py")
    add_test(NAME toneferry.local_media.authorized_sources COMMAND "${Python3_EXECUTABLE}"
             "${CMAKE_CURRENT_SOURCE_DIR}/architecture/test_authorized_local_sources.py")
    add_test(NAME toneferry.DB-06.storage_schema COMMAND "${Python3_EXECUTABLE}"
             "${CMAKE_CURRENT_SOURCE_DIR}/architecture/test_plugin_storage_schema.py")
    add_test(NAME toneferry.DB-15.schema COMMAND "${Python3_EXECUTABLE}"
             "${CMAKE_CURRENT_SOURCE_DIR}/architecture/test_queue_resume_schema.py")
elseif(EXISTS "/etc/arch-release")
    message(WARNING "Python tests skipped. Install with: sudo pacman -S --needed python\n"
        "Or install all build dependencies: ./scripts/install_arch_deps.sh")
endif()
catch_discover_tests(toneferry_tests TEST_SPEC "~[offline-acceptance]" TEST_PREFIX "toneferry."
                    DISCOVERY_MODE PRE_TEST)
