target_sources(toneferry_tests PRIVATE execution_workers.cpp local_selection.cpp)

if(TONEFERRY_BUILD_DESKTOP)
    qt_add_executable(toneferry_desktop_lifecycle desktop_lifecycle.cpp)
    target_link_libraries(toneferry_desktop_lifecycle PRIVATE toneferry_desktop_shell toneferry_smoke_session Qt6::Widgets)
    set_target_properties(toneferry_desktop_lifecycle PROPERTIES CXX_SCAN_FOR_MODULES ON)
    toneferry_enable_warnings(toneferry_desktop_lifecycle)
    foreach(scenario success missing_track close_pending shutdown_from_completion close_from_completion)
        add_test(NAME toneferry.desktop.${scenario} COMMAND toneferry_desktop_lifecycle ${scenario})
        set_tests_properties(toneferry.desktop.${scenario} PROPERTIES ENVIRONMENT "QT_QPA_PLATFORM=offscreen" TIMEOUT 10)
    endforeach()
endif()

if(TONEFERRY_BUILD_SAMPLE_PREVIEW)
    target_sources(toneferry_tests PRIVATE sample_decoder.cpp)
    target_compile_definitions(toneferry_tests PRIVATE "TONE_FERRY_SAMPLE_ASSET=\"${toneferry_sample_asset}\"")
    target_link_libraries(toneferry_tests PRIVATE toneferry_sample_decoder)
    add_test(NAME toneferry.sample.embedded_resource COMMAND toneferry_sample_preview --check-sample)
    add_executable(toneferry_sample_lifetime sample_playback_lifetime.cpp)
    target_link_libraries(toneferry_sample_lifetime PRIVATE toneferry_platform_arch_sample_playback Qt6::Core)
    toneferry_enable_warnings(toneferry_sample_lifetime)
    add_test(NAME toneferry.sample.lifecycle COMMAND toneferry_sample_lifetime)
    set_tests_properties(toneferry.sample.embedded_resource toneferry.sample.lifecycle PROPERTIES TIMEOUT 15)
endif()

if(TONEFERRY_BUILD_QT_AUDIO_OUTPUT)
    add_executable(toneferry_qt_audio_tests qt_audio_output.cpp)
    target_link_libraries(toneferry_qt_audio_tests PRIVATE toneferry_arch_qt_audio_output Qt6::Core Catch2::Catch2WithMain)
    if(TARGET toneferry_arch_wslg_audio_output)
        target_link_libraries(toneferry_qt_audio_tests PRIVATE toneferry_arch_wslg_audio_output)
        target_compile_definitions(toneferry_qt_audio_tests PRIVATE TONE_FERRY_WSLG_AUDIO)
        if(EXISTS "/mnt/wslg/PulseServer" AND "$ENV{PULSE_SERVER}" MATCHES "^(unix:)?/mnt/wslg/PulseServer$")
            add_test(NAME toneferry.wslg.output COMMAND toneferry_qt_audio_tests "[wslg-output]")
            set_tests_properties(toneferry.wslg.output PROPERTIES TIMEOUT 15)
        endif()
    endif()
    toneferry_enable_warnings(toneferry_qt_audio_tests)
    add_test(NAME toneferry.qt_audio.buffer COMMAND toneferry_qt_audio_tests "[qt-buffer]")
    if(CMAKE_SYSTEM_NAME STREQUAL "Linux")
        add_test(NAME toneferry.qt_audio.no_device COMMAND toneferry_qt_audio_tests "[qt-no-device]")
        set_tests_properties(toneferry.qt_audio.no_device PROPERTIES
            ENVIRONMENT "QT_AUDIO_BACKEND=pulseaudio;PULSE_SERVER=unix:/dev/null" TIMEOUT 10)
        if(NOT TONEFERRY_ENABLE_SANITIZERS)
            # Preloading pthread_create would conflict with sanitizer interceptors.
            add_library(toneferry_qt_thread_start_failure SHARED ../support/qt_thread_start_failure.cpp)
            toneferry_enable_warnings(toneferry_qt_thread_start_failure)
            add_dependencies(toneferry_qt_audio_tests toneferry_qt_thread_start_failure)
            add_test(NAME toneferry.qt_audio.thread_start_failure COMMAND toneferry_qt_audio_tests "[qt-thread-start-failure]")
            set_tests_properties(toneferry.qt_audio.thread_start_failure PROPERTIES
                ENVIRONMENT "LD_PRELOAD=$<TARGET_FILE:toneferry_qt_thread_start_failure>" TIMEOUT 5)
        endif()
    endif()
endif()

if(TONEFERRY_BUILD_FFMPEG_ADAPTER)
    target_sources(toneferry_tests PRIVATE local_flac_decoder.cpp flac_unsupported.cpp)
    target_compile_definitions(toneferry_tests PRIVATE
        "TONE_FERRY_LOCAL_MEDIA_SAMPLE=\"${PROJECT_SOURCE_DIR}/assets/audio/sample.flac\""
        "TONE_FERRY_FLAC_FIXTURES=\"${PROJECT_SOURCE_DIR}/tests/fixtures\"")
    target_link_libraries(toneferry_tests PRIVATE toneferry_platform_ffmpeg)
endif()

if(TARGET toneferry_arch_local_lyrics)
    target_sources(toneferry_tests PRIVATE local_lyrics.cpp)
    target_link_libraries(toneferry_tests PRIVATE toneferry_arch_local_lyrics)
endif()

if(TONEFERRY_BUILD_QUICKJS_ADAPTER)
    add_executable(toneferry_quickjs_tests official_plugin_startup.cpp)
    target_link_libraries(toneferry_quickjs_tests PRIVATE
        toneferry_test_support toneferry::quickjs_adapter toneferry_arch_local_file_host Threads::Threads
        Catch2::Catch2WithMain)
    if(TONEFERRY_BUILD_FFMPEG_ADAPTER)
        target_compile_definitions(toneferry_quickjs_tests PRIVATE TONE_FERRY_TEST_LOCAL_FLAC)
        target_link_libraries(toneferry_quickjs_tests PRIVATE toneferry_platform_ffmpeg)
        if(TONEFERRY_BUILD_QT_AUDIO_OUTPUT)
            target_compile_definitions(toneferry_quickjs_tests PRIVATE TONE_FERRY_TEST_QT_DEVICE)
            target_link_libraries(toneferry_quickjs_tests PRIVATE toneferry_arch_qt_audio_output Qt6::Core)
        endif()
    endif()
    add_dependencies(toneferry_quickjs_tests toneferry_quickjs_startup_worker toneferry_quickjs_blocking_worker_fixture)
    target_link_options(toneferry_quickjs_tests PRIVATE "LINKER:--wrap=kill" "LINKER:--wrap=posix_spawn")
    target_compile_definitions(toneferry_quickjs_tests PRIVATE
        "TONE_FERRY_LOCAL_MEDIA_SAMPLE=\"${PROJECT_SOURCE_DIR}/assets/audio/sample.flac\""
        "TONE_FERRY_LOCAL_FILE_PROVIDER_SOURCE=\"${PROJECT_SOURCE_DIR}/plugins/local_file/index.js\""
        "TONE_FERRY_QUICKJS_STARTUP_WORKER=\"$<TARGET_FILE:toneferry_quickjs_startup_worker>\""
        "TONE_FERRY_QUICKJS_BLOCKING_WORKER_FIXTURE=\"$<TARGET_FILE:toneferry_quickjs_blocking_worker_fixture>\"")
    toneferry_enable_warnings(toneferry_quickjs_tests)
    catch_discover_tests(toneferry_quickjs_tests TEST_SPEC "~[qt-device]" TEST_PREFIX "toneferry.quickjs." DISCOVERY_MODE PRE_TEST
                        PROPERTIES TIMEOUT 15)
endif()

if(TONEFERRY_DESKTOP_PIPEWIRE AND NOT TONEFERRY_BUILD_QT_AUDIO_OUTPUT AND
   CMAKE_CXX_COMPILER_ID STREQUAL "Clang" AND CMAKE_CXX_COMPILER_VERSION MATCHES "^23[.]")
    # en: Match the desktop's module variant. Clang 23 crashes importing mixed Core BMIs in Catch2.
    # zh_CN: 与桌面使用相同模块变体，避免 Clang 23 在 Catch2 中导入混合 Core BMI 时崩溃。
    target_compile_options(toneferry_tests PRIVATE -fno-direct-access-external-data)
endif()

if(TARGET toneferry_desktop_local_playback AND TARGET toneferry_arch_qt_audio_output)
    toneferry_require_package(SQLite3 sqlite 3.35)
    toneferry_require_package(Qt6 qt6-base 6.8 COMPONENTS Test)
    qt_add_executable(toneferry_desktop_local_playback_tests desktop_local_playback.cpp playback_view_model.cpp)
    if(CMAKE_SYSTEM_NAME STREQUAL "Linux" AND TONEFERRY_UUID_BACKEND MATCHES "^(auto|libuuid)$")
        target_link_options(toneferry_desktop_local_playback_tests PRIVATE "LINKER:--wrap=uuid_generate_random")
        target_compile_definitions(toneferry_desktop_local_playback_tests PRIVATE TONEFERRY_TEST_WRAP_UUID)
    endif()
    target_link_libraries(toneferry_desktop_local_playback_tests PRIVATE
        toneferry_desktop_local_playback FluentQt::FluentQt toneferry_test_support toneferry_arch_qt_audio_output
        Qt6::Widgets Qt6::Test Qt6::MultimediaPrivate SQLite3::SQLite3 toneferry_arch_instance_lock Catch2::Catch2)
    add_dependencies(toneferry_desktop_local_playback_tests toneferry_desktop)
    get_target_property(zh_catalog toneferry_desktop TONEFERRY_ZH_CATALOG)
    if(zh_catalog)
        target_compile_definitions(toneferry_desktop_local_playback_tests PRIVATE TONE_FERRY_ZH_CATALOG="${zh_catalog}")
    endif()
    target_compile_definitions(toneferry_desktop_local_playback_tests PRIVATE
        "TONE_FERRY_DESKTOP_BINARY=\"$<TARGET_FILE:toneferry_desktop>\""
        "TONE_FERRY_SAMPLE=\"${PROJECT_SOURCE_DIR}/assets/audio/sample.flac\""
        "TONE_FERRY_PROVIDER=\"${PROJECT_SOURCE_DIR}/plugins/local_file/index.js\""
        "TONE_FERRY_SEEK_FIXTURES=\"${CMAKE_CURRENT_SOURCE_DIR}/../fixtures\""
        "TONE_FERRY_WORKER=\"$<TARGET_FILE:toneferry_quickjs_startup_worker>\"")
    set_target_properties(toneferry_desktop_local_playback_tests PROPERTIES CXX_SCAN_FOR_MODULES ON)
    toneferry_enable_warnings(toneferry_desktop_local_playback_tests)
    add_test(NAME toneferry.desktop.local_playback COMMAND toneferry_desktop_local_playback_tests "~[desktop-signed-provider]~[desktop-playback-vm]~[desktop-restored-play]~[desktop-queue-restart]~[desktop-queue-navigation]~[desktop-local-library]~[desktop-local-lyrics]~[desktop-fullscreen-queue]~[desktop-fullscreen-controls]~[desktop-settings]~[desktop-suggestions]")
    add_test(NAME toneferry.desktop.local_playback.signed_provider COMMAND toneferry_desktop_local_playback_tests "[desktop-signed-provider]")
    add_test(NAME toneferry.desktop.local_playback.suggestions COMMAND toneferry_desktop_local_playback_tests "[desktop-suggestions]")
    add_test(NAME toneferry.desktop.local_playback.settings COMMAND toneferry_desktop_local_playback_tests "[desktop-settings]~[desktop-startup-ux]")
    add_test(NAME toneferry.desktop.local_playback.startup_ux COMMAND toneferry_desktop_local_playback_tests "[desktop-startup-ux]")
    add_test(NAME toneferry.desktop.settings_focus_125 COMMAND toneferry_desktop_local_playback_tests "desktop settings focus rings*")
    add_test(NAME toneferry.desktop.theme_popup_125 COMMAND toneferry_desktop_local_playback_tests "[theme-popup]")
    set_tests_properties(toneferry.desktop.settings_focus_125 toneferry.desktop.theme_popup_125 PROPERTIES
        ENVIRONMENT "QT_QPA_PLATFORM=offscreen;QT_STYLE_OVERRIDE=Fusion;QT_FONT_DPI=96;QT_SCALE_FACTOR=1.25" TIMEOUT 20)
    add_test(NAME toneferry.desktop.playback_view_model COMMAND toneferry_desktop_local_playback_tests "[desktop-playback-vm]")
    add_test(NAME toneferry.desktop.local_playback.restored COMMAND toneferry_desktop_local_playback_tests "[desktop-restored-play]~[desktop-revalidate]")
    add_test(NAME toneferry.desktop.local_playback.restored.revalidate COMMAND toneferry_desktop_local_playback_tests "[desktop-revalidate]")
    add_test(NAME toneferry.desktop.local_playback.queue_restart COMMAND toneferry_desktop_local_playback_tests "[desktop-queue-restart]")
    add_test(NAME toneferry.desktop.local_playback.queue_navigation COMMAND toneferry_desktop_local_playback_tests "[desktop-queue-navigation]")
    add_test(NAME toneferry.desktop.local_playback.library COMMAND toneferry_desktop_local_playback_tests "[desktop-local-library]")
    add_test(NAME toneferry.desktop.local_playback.lyrics COMMAND toneferry_desktop_local_playback_tests "[desktop-local-lyrics]")
    add_test(NAME toneferry.desktop.local_playback.fullscreen_queue COMMAND toneferry_desktop_local_playback_tests "[desktop-fullscreen-queue]")
    add_test(NAME toneferry.desktop.local_playback.fullscreen_controls COMMAND toneferry_desktop_local_playback_tests "[desktop-fullscreen-controls]")
    set_tests_properties(toneferry.desktop.local_playback.signed_provider toneferry.desktop.playback_view_model toneferry.desktop.local_playback toneferry.desktop.local_playback.restored
        toneferry.desktop.local_playback.restored.revalidate
        toneferry.desktop.local_playback.queue_restart toneferry.desktop.local_playback.queue_navigation
        toneferry.desktop.local_playback.library toneferry.desktop.local_playback.lyrics toneferry.desktop.local_playback.fullscreen_queue
        toneferry.desktop.local_playback.fullscreen_controls toneferry.desktop.local_playback.settings
        toneferry.desktop.local_playback.suggestions toneferry.desktop.local_playback.startup_ux PROPERTIES
        ENVIRONMENT "QT_QPA_PLATFORM=offscreen;QT_STYLE_OVERRIDE=Fusion" TIMEOUT 20)
endif()

if(CMAKE_SYSTEM_NAME STREQUAL "Linux")
    toneferry_require_package(SQLite3 sqlite 3.35)
    add_dependencies(toneferry_tests toneferry_database_maintenance)
    target_sources(toneferry_tests PRIVATE database_local_search.cpp database_service.cpp instance_lock.cpp)
    target_link_libraries(toneferry_tests PRIVATE toneferry::core_data toneferry_arch_instance_lock toneferry_arch_local_file_host SQLite3::SQLite3)
    target_compile_definitions(toneferry_tests PRIVATE
        "TONE_FERRY_DATABASE_MAINTENANCE_BINARY=\"$<TARGET_FILE:toneferry_database_maintenance>\"")
endif()

if(TARGET toneferry_arch_media_control)
    target_sources(toneferry_tests PRIVATE media_control.cpp)
    target_link_libraries(toneferry_tests PRIVATE toneferry_arch_media_control)
endif()

if(TARGET toneferry_arch_instance_bus)
    toneferry_require_package(Qt6 qt6-base 6.8 COMPONENTS DBus)
    find_program(TONEFERRY_DBUS_RUN_SESSION dbus-run-session REQUIRED)
    add_executable(toneferry_instance_bus_tests instance_bus.cpp)
    add_dependencies(toneferry_tests toneferry_instance_bus_tests)
    target_link_libraries(toneferry_instance_bus_tests PRIVATE toneferry_arch_instance_bus
        toneferry_arch_instance_lock Qt6::DBus Catch2::Catch2)
    toneferry_enable_warnings(toneferry_instance_bus_tests)
    add_test(NAME toneferry.desktop.instance_bus
        COMMAND "${TONEFERRY_DBUS_RUN_SESSION}" -- "$<TARGET_FILE:toneferry_instance_bus_tests>" "[instance-bus]")
    add_test(NAME toneferry.desktop.instance_no_bus COMMAND toneferry_instance_bus_tests "[instance-no-bus]")
    set_tests_properties(toneferry.desktop.instance_no_bus PROPERTIES ENVIRONMENT "DBUS_SESSION_BUS_ADDRESS=unix:path=/dev/null")
    set_tests_properties(toneferry.desktop.instance_bus toneferry.desktop.instance_no_bus PROPERTIES TIMEOUT 15)
endif()

if(TARGET toneferry_arch_mpris)
    add_executable(toneferry_mpris_tests mpris.cpp)
    set_target_properties(toneferry_mpris_tests PROPERTIES AUTOMOC ON)
    add_dependencies(toneferry_tests toneferry_mpris_tests)
    target_link_libraries(toneferry_mpris_tests PRIVATE toneferry_arch_media_control Qt6::DBus Catch2::Catch2)
    toneferry_enable_warnings(toneferry_mpris_tests)
    add_test(NAME toneferry.desktop.mpris
        COMMAND "${TONEFERRY_DBUS_RUN_SESSION}" -- "$<TARGET_FILE:toneferry_mpris_tests>" "[mpris]")
    add_test(NAME toneferry.desktop.mpris_offline COMMAND toneferry_mpris_tests "[mpris-offline]")
    set_tests_properties(toneferry.desktop.mpris_offline PROPERTIES ENVIRONMENT "DBUS_SESSION_BUS_ADDRESS=unix:path=/dev/null")
    set_tests_properties(toneferry.desktop.mpris toneferry.desktop.mpris_offline PROPERTIES TIMEOUT 15)
endif()

if(TARGET toneferry_arch_pipewire_output)
    add_executable(toneferry_pipewire_tests pipewire_audio_output.cpp)
    target_link_libraries(toneferry_pipewire_tests PRIVATE toneferry_arch_pipewire_output Catch2::Catch2WithMain)
    toneferry_enable_warnings(toneferry_pipewire_tests)
    add_test(NAME toneferry.pipewire.no_device COMMAND toneferry_pipewire_tests "[pw-offline]")
    set_tests_properties(toneferry.pipewire.no_device PROPERTIES ENVIRONMENT "PIPEWIRE_REMOTE=/dev/null" TIMEOUT 6)
    add_test(NAME toneferry.pipewire.lifecycle COMMAND dbus-run-session --
        "${PROJECT_SOURCE_DIR}/scripts/with_ci_audio.sh" $<TARGET_FILE:toneferry_pipewire_tests> "[pw-private]")
    set_tests_properties(toneferry.pipewire.lifecycle PROPERTIES TIMEOUT 30)
    add_test(NAME toneferry.pipewire.fixed_route COMMAND bash
        "${CMAKE_CURRENT_SOURCE_DIR}/pipewire_route.sh" $<TARGET_FILE:toneferry_pipewire_tests>)

    add_executable(toneferry_pipewire_session_tests pipewire_playback_session.cpp)
    target_link_libraries(toneferry_pipewire_session_tests PRIVATE toneferry_arch_pipewire_output
        toneferry_arch_local_playback_session toneferry_test_support Catch2::Catch2WithMain)
    target_compile_definitions(toneferry_pipewire_session_tests PRIVATE
        "TONE_FERRY_SAMPLE=\"${PROJECT_SOURCE_DIR}/tests/fixtures/keyboard_seek.flac\""
        "TONE_FERRY_PROVIDER=\"${PROJECT_SOURCE_DIR}/plugins/local_file/index.js\""
        "TONE_FERRY_WORKER=\"$<TARGET_FILE:toneferry_quickjs_startup_worker>\"")
    add_dependencies(toneferry_pipewire_session_tests toneferry_quickjs_startup_worker)
    toneferry_enable_warnings(toneferry_pipewire_session_tests)
    add_test(NAME toneferry.pipewire.session_route COMMAND bash
        "${CMAKE_CURRENT_SOURCE_DIR}/pipewire_route.sh" $<TARGET_FILE:toneferry_pipewire_session_tests> session)
    add_test(NAME toneferry.pipewire.route_evidence COMMAND bash
        "${CMAKE_CURRENT_SOURCE_DIR}/pipewire_route.sh" $<TARGET_FILE:toneferry_pipewire_session_tests> evidence
        "${PROJECT_SOURCE_DIR}/scripts/check_pipewire_route.py")
    add_test(NAME toneferry.pipewire.follow_evidence COMMAND bash
        "${CMAKE_CURRENT_SOURCE_DIR}/pipewire_follow.sh" $<TARGET_FILE:toneferry_pipewire_session_tests>
        "${PROJECT_SOURCE_DIR}/scripts/check_pipewire_route.py")
    set_tests_properties(toneferry.pipewire.follow_evidence toneferry.pipewire.fixed_route toneferry.pipewire.session_route
        toneferry.pipewire.route_evidence PROPERTIES TIMEOUT 35)
endif()
