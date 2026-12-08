target_sources(toneferry_tests PRIVATE offline_playback_acceptance.cpp)

# Keep both required IDs visible even while their scenarios are only placeholders.
add_test(NAME toneferry.FIRST-01 COMMAND toneferry_tests FIRST-01 --warn NoAssertions)
add_test(NAME toneferry.LOCAL-01 COMMAND toneferry_tests LOCAL-01 --warn NoAssertions)
if(TONEFERRY_REQUIRE_OFFLINE_ACCEPTANCE)
    # The nested CTest run must not overwrite the outer run's test logs.
    set(offline_acceptance_runner "${PROJECT_BINARY_DIR}/offline-acceptance-runner")
    file(GENERATE OUTPUT "${offline_acceptance_runner}/CTestTestfile.cmake"
        CONTENT "subdirs([==[${CMAKE_CURRENT_BINARY_DIR}]==])\n")
    add_test(NAME toneferry.offline-acceptance
        COMMAND "${CMAKE_COMMAND}"
            "-DCTEST_COMMAND=${CMAKE_CTEST_COMMAND}"
            "-DTEST_CONFIG=$<CONFIG>"
            -P "${PROJECT_SOURCE_DIR}/cmake/run_offline_acceptance.cmake"
        WORKING_DIRECTORY "${offline_acceptance_runner}")
else()
    # Enable each case in development once it is wired; do not reinterpret Catch2 failures as skips.
    set_tests_properties(toneferry.FIRST-01 toneferry.LOCAL-01 PROPERTIES DISABLED TRUE)
endif()

if(TARGET toneferry_desktop_local_playback_tests)
    # The desktop subdirectory owns both install rules; the top-level installer would rewrite the user's manifest.
    add_test(NAME toneferry.desktop.installed_runtime COMMAND bash
        "${CMAKE_CURRENT_SOURCE_DIR}/installed_desktop_smoke.sh" "${CMAKE_COMMAND}"
        "$<TARGET_PROPERTY:toneferry_desktop,BINARY_DIR>"
        "$<CONFIG>" "${CMAKE_INSTALL_BINDIR}" "$<TARGET_FILE:toneferry_desktop_local_playback_tests>"
        "$<BOOL:${TONEFERRY_LOCAL_PROVIDER_ARCHIVE}>")
    set_tests_properties(toneferry.desktop.installed_runtime PROPERTIES TIMEOUT 30)
endif()
