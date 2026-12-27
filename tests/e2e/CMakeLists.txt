target_sources(toneferry_tests PRIVATE offline_playback_acceptance.cpp)

# Keep both required IDs visible, including builds without an installable desktop.
set(local_runner toneferry_tests)
if(TARGET toneferry_desktop_local_playback_tests)
    include(GNUInstallDirs)
    target_sources(toneferry_tests PRIVATE local_provider_package.cpp)
    set_property(SOURCE local_provider_package.cpp TARGET_DIRECTORY toneferry_tests APPEND PROPERTY COMPILE_DEFINITIONS
        "TONE_FERRY_WORKER=\"$<TARGET_FILE:toneferry_quickjs_startup_worker>\""
        "TONE_FERRY_TEST_BINDIR=\"${CMAKE_INSTALL_FULL_BINDIR}\""
        "TONE_FERRY_TEST_DATADIR=\"${CMAKE_INSTALL_FULL_DATADIR}\"")
    target_link_libraries(toneferry_tests PRIVATE toneferry_desktop_provider toneferry::quickjs_adapter toneferry_arch_local_file_host
        toneferry_platform_ffmpeg toneferry_arch_qt_audio_output Qt6::MultimediaPrivate)
    set_property(SOURCE offline_playback_acceptance.cpp TARGET_DIRECTORY toneferry_tests APPEND PROPERTY COMPILE_DEFINITIONS
        "TONE_FERRY_LOCAL_PROVIDER_SOURCE=\"${PROJECT_SOURCE_DIR}/plugins/local_file/index.js\""
        "TONE_FERRY_LOCAL_REPLACEMENT_SAMPLE=\"${PROJECT_SOURCE_DIR}/tests/fixtures/last_sample.flac\""
        "TONE_FERRY_DESKTOP_ACCEPTANCE_RUNNER=\"$<TARGET_FILE:toneferry_desktop_local_playback_tests>\"")
    add_dependencies(toneferry_tests toneferry_desktop_local_playback_tests)
    # Stage from the desktop subdirectory to leave the top-level install manifest alone.
    set(stage_desktop bash "${CMAKE_CURRENT_SOURCE_DIR}/installed_desktop_smoke.sh" "${CMAKE_COMMAND}"
        "$<TARGET_PROPERTY:toneferry_desktop,BINARY_DIR>" "$<CONFIG>" "${CMAKE_INSTALL_BINDIR}")
    set(signed_desktop "$<BOOL:${TONEFERRY_LOCAL_PROVIDER_ARCHIVE}>")
    find_package(Python3 QUIET COMPONENTS Interpreter)
    if(Python3_Interpreter_FOUND AND TARGET toneferry_stage_local_provider)
        add_test(NAME toneferry.desktop.installed_provider_invalid_signature COMMAND ${stage_desktop}
            "$<TARGET_FILE:toneferry_desktop_local_playback_tests>" "${signed_desktop}"
            --invalid-signature "${Python3_EXECUTABLE}")
        set_tests_properties(toneferry.desktop.installed_provider_invalid_signature PROPERTIES
            TIMEOUT 30 RESOURCE_LOCK desktop_install)
        if(TONEFERRY_LOCAL_PROVIDER_PUBLIC_KEY STREQUAL "197f6b23e16c8532c6abc838facd5ea789be0c76b2920334039bfa8b3d368d61")
            add_test(NAME toneferry.desktop.installed_provider_slots COMMAND ${stage_desktop}
                "${Python3_EXECUTABLE}" "${signed_desktop}" --provider-slots
                "${CMAKE_CURRENT_SOURCE_DIR}/installed_provider_slots.py")
            set_tests_properties(toneferry.desktop.installed_provider_slots PROPERTIES
                TIMEOUT 60 RESOURCE_LOCK desktop_install)
        endif()
        set(official_archive)
        if(TARGET toneferry_deploy_provider AND TARGET toneferry_arch_wslg_audio_output
           AND EXISTS "/mnt/wslg/PulseServer" AND "$ENV{PULSE_SERVER}" MATCHES "^(unix:)?/mnt/wslg/PulseServer$")
            find_program(TONEFERRY_WSLG_BWRAP bwrap)
            find_program(TONEFERRY_WSLG_FFMPEG ffmpeg)
            if(TONEFERRY_WSLG_BWRAP AND TONEFERRY_WSLG_FFMPEG AND TONEFERRY_DBUS_RUN_SESSION)
                add_test(NAME toneferry.desktop.wslg_audio COMMAND "${Python3_EXECUTABLE}" -B
                    "${CMAKE_CURRENT_SOURCE_DIR}/wslg_audio.py" "$<TARGET_FILE:toneferry_desktop>")
                set_tests_properties(toneferry.desktop.wslg_audio PROPERTIES TIMEOUT 60)
            endif()
        endif()
        if(TARGET toneferry_deploy_provider)
            add_test(NAME toneferry.desktop.build_tree_provider COMMAND "${Python3_EXECUTABLE}"
                "${CMAKE_CURRENT_SOURCE_DIR}/build_tree_provider.py" "${PROJECT_BINARY_DIR}"
                "${TONEFERRY_LOCAL_PROVIDER_ARCHIVE}" "${TONEFERRY_LOCAL_PROVIDER_PUBLIC_KEY}")
        endif()
        if(TONEFERRY_OFFICIAL_PROVIDER OR TONEFERRY_LOCAL_PROVIDER_ARCHIVE STREQUAL "${PROJECT_SOURCE_DIR}/plugins/local_file/local-provider.toneplugin")
            set(official_archive "${TONEFERRY_LOCAL_PROVIDER_ARCHIVE}")
        endif()
        add_test(NAME toneferry.local_media.distribution COMMAND "${Python3_EXECUTABLE}"
            "${CMAKE_CURRENT_SOURCE_DIR}/local_provider_distribution.py" "$<TARGET_FILE:toneferry_stage_local_provider>"
            ${official_archive})
    endif()
    if(Python3_Interpreter_FOUND AND TARGET toneferry_arch_instance_bus)
        add_test(NAME toneferry.desktop.arch_stability COMMAND "${Python3_EXECUTABLE}" -B
            "${CMAKE_CURRENT_SOURCE_DIR}/test_arch_stability.py")
        add_test(NAME toneferry.desktop.first_pcm_probe COMMAND "${Python3_EXECUTABLE}" -B
            "${CMAKE_CURRENT_SOURCE_DIR}/test_arch_first_pcm.py")
        set(open_test "${CMAKE_CURRENT_SOURCE_DIR}/desktop_open.py" "${PROJECT_SOURCE_DIR}/assets/audio/sample.flac")
        add_test(NAME toneferry.desktop.installed_open COMMAND ${stage_desktop}
            "${Python3_EXECUTABLE}" "${signed_desktop}" --open-files ${open_test})
        set_tests_properties(toneferry.desktop.installed_open PROPERTIES TIMEOUT 30 RESOURCE_LOCK desktop_install)
        if(TONEFERRY_REQUIRE_OFFLINE_ACCEPTANCE AND TONEFERRY_LOCAL_PROVIDER_ARCHIVE)
            add_test(NAME toneferry.desktop.installed_open_playback
                COMMAND unshare --user --map-root-user --net -- ${stage_desktop}
                "${Python3_EXECUTABLE}" "${signed_desktop}" --open-files ${open_test} --playback)
            add_test(NAME toneferry.desktop.installed_media_control
                COMMAND unshare --user --map-root-user --net -- ${TONEFERRY_DBUS_RUN_SESSION} -- ${stage_desktop}
                "${Python3_EXECUTABLE}" "${signed_desktop}" --open-files
                "${CMAKE_CURRENT_SOURCE_DIR}/desktop_media.py" "${PROJECT_SOURCE_DIR}/tests/fixtures/keyboard_seek.flac")
            set_tests_properties(toneferry.desktop.installed_open_playback toneferry.desktop.installed_media_control
                PROPERTIES TIMEOUT 40 RESOURCE_LOCK desktop_install)
        endif()
    endif()
    set(local_runner ${stage_desktop} "$<TARGET_FILE:toneferry_tests>" "${signed_desktop}")
    add_test(NAME toneferry.local_media.installed_revocation COMMAND ${local_runner}
        "LOCAL-01 revoked playback reference" --warn NoAssertions)
    add_test(NAME toneferry.local_media.installed_provider_isolation COMMAND ${local_runner}
        "LOCAL-01 provider isolation" --warn NoAssertions)
    add_test(NAME toneferry.local_media.installed_file_replacement COMMAND ${local_runner}
        "LOCAL-01 installed file replacement" --warn NoAssertions)
    add_test(NAME toneferry.desktop.installed_runtime COMMAND ${stage_desktop}
        "$<TARGET_FILE:toneferry_desktop_local_playback_tests>" "${signed_desktop}")
    if(TONEFERRY_LOCAL_PROVIDER_ARCHIVE)
        add_test(NAME toneferry.desktop.installed_provider_missing COMMAND ${stage_desktop}
            "$<TARGET_FILE:toneferry_desktop_local_playback_tests>" "${signed_desktop}" --remove-provider)
        set_tests_properties(toneferry.desktop.installed_provider_missing PROPERTIES TIMEOUT 30 RESOURCE_LOCK desktop_install)
    endif()
    if(TONEFERRY_REQUIRE_OFFLINE_ACCEPTANCE)
        list(PREPEND local_runner unshare --user --map-root-user --net --)
        add_test(NAME toneferry.local_media.installed_playback COMMAND ${local_runner} --pipewire
            "LOCAL-01 installed controlled playback" --warn NoAssertions)
        add_test(NAME toneferry.local_media.installed_missing_file
            COMMAND unshare --user --map-root-user --net -- ${stage_desktop}
                "$<TARGET_FILE:toneferry_desktop_local_playback_tests>" "${signed_desktop}" --pipewire
                "LOCAL-01 installed missing file recovery" --warn NoAssertions)
        add_test(NAME toneferry.desktop.installed_sample_playback
            COMMAND unshare --user --map-root-user --net -- ${stage_desktop}
                "$<TARGET_FILE:toneferry_desktop_local_playback_tests>" "${signed_desktop}" --pipewire
                "FIRST-01 installed sample playback" --warn NoAssertions)
        add_test(NAME toneferry.desktop.installed_local_file_playback
            COMMAND unshare --user --map-root-user --net -- ${stage_desktop}
                "$<TARGET_FILE:toneferry_desktop_local_playback_tests>" "${signed_desktop}" --pipewire
                "FIRST-01 installed sample and local file playback" --warn NoAssertions)
        add_test(NAME toneferry.desktop.installed_local_source_toggle
            COMMAND unshare --user --map-root-user --net -- ${stage_desktop}
                "$<TARGET_FILE:toneferry_desktop_local_playback_tests>" "${signed_desktop}" --pipewire
                "FIRST-01 installed local source toggle" --warn NoAssertions)
        set_tests_properties(toneferry.desktop.installed_sample_playback toneferry.desktop.installed_local_file_playback
            toneferry.desktop.installed_local_source_toggle PROPERTIES TIMEOUT 40 RESOURCE_LOCK desktop_install)
        set_tests_properties(toneferry.local_media.installed_playback PROPERTIES TIMEOUT 30 RESOURCE_LOCK desktop_install)
        set_tests_properties(toneferry.local_media.installed_missing_file PROPERTIES TIMEOUT 40 RESOURCE_LOCK desktop_install)
        list(APPEND local_runner --pipewire)
    endif()
    set_tests_properties(toneferry.local_media.installed_revocation toneferry.local_media.installed_provider_isolation
        toneferry.local_media.installed_file_replacement toneferry.desktop.installed_runtime PROPERTIES TIMEOUT 30 RESOURCE_LOCK desktop_install)
endif()
add_test(NAME toneferry.FIRST-01 COMMAND ${local_runner} FIRST-01 --warn NoAssertions)
add_test(NAME toneferry.LOCAL-01 COMMAND ${local_runner} LOCAL-01 --warn NoAssertions)
set_tests_properties(toneferry.FIRST-01 toneferry.LOCAL-01 PROPERTIES RESOURCE_LOCK desktop_install TIMEOUT 60)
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
    set_tests_properties(toneferry.offline-acceptance PROPERTIES RESOURCE_LOCK desktop_install)
else()
    # Device-backed acceptance is opt-in; the strict preset never reinterprets failures as skips.
    set_tests_properties(toneferry.FIRST-01 toneferry.LOCAL-01 PROPERTIES DISABLED TRUE)
endif()
