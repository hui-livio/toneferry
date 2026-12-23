if(TONEFERRY_BUILD_SAMPLE_PREVIEW)
    add_executable(toneferry_sample_preview app/sample_preview_main.cpp)
    target_link_libraries(toneferry_sample_preview PRIVATE
        toneferry_platform_arch_sample_playback toneferry_sample_resource Qt6::Widgets)
    toneferry_enable_warnings(toneferry_sample_preview)
endif()

if(TONEFERRY_BUILD_DESKTOP)
    qt_standard_project_setup(REQUIRES 6.8)
    qt_add_library(toneferry_desktop_shell STATIC app/desktop_shell.cpp)
    target_sources(toneferry_desktop_shell PUBLIC FILE_SET CXX_MODULES FILES app/desktop_shell.cppm)
    target_link_libraries(toneferry_desktop_shell PUBLIC toneferry::core_application PRIVATE Qt6::Widgets)
    toneferry_enable_warnings(toneferry_desktop_shell)

    set_target_properties(toneferry_desktop_shell PROPERTIES CXX_SCAN_FOR_MODULES ON AUTOMOC OFF AUTOUIC OFF)
endif()

if(TARGET toneferry_arch_local_playback_session)
    find_package(FluentQt 1.13.5 CONFIG QUIET GLOBAL)
    if(NOT TARGET FluentQt::FluentQt)
        message(FATAL_ERROR "Fluent-Qt 1.13.5 SDK required. On Arch Linux run: ./scripts/install_arch_deps.sh --fluent")
    endif()
    add_library(toneferry_desktop_models STATIC services/output_preferences.cpp)
    target_sources(toneferry_desktop_models PUBLIC FILE_SET CXX_MODULES FILES
        view_model/playback_view_model.cppm view_model/local_routes.cppm
        services/output_preferences.cppm services/playback_service.cppm services/local_library_service.cppm)
    target_link_libraries(toneferry_desktop_models PUBLIC toneferry_arch_local_playback_session)
    target_link_libraries(toneferry_desktop_models PRIVATE toneferry_core_data)
    toneferry_enable_warnings(toneferry_desktop_models)
    set_target_properties(toneferry_desktop_models PROPERTIES AUTOMOC OFF AUTOUIC OFF)

    add_subdirectory(component)
    add_subdirectory(view)
    add_library(toneferry_desktop_local_playback STATIC app/local_playback.cpp)
    target_sources(toneferry_desktop_local_playback PUBLIC FILE_SET CXX_MODULES FILES app/local_playback.cppm app/open_requests.cppm)
    target_link_libraries(toneferry_desktop_local_playback PUBLIC toneferry_desktop_models
        PRIVATE toneferry_desktop_pages Qt6::Widgets FluentQt::FluentQt)
    qt_add_resources(toneferry_desktop_local_playback toneferry_desktop_design
        PREFIX "/toneferry" BASE "${PROJECT_SOURCE_DIR}"
        FILES "${PROJECT_SOURCE_DIR}/design/tokens/toneferry-tokens.json"
              "${PROJECT_SOURCE_DIR}/assets/branding/toneferry-icon-preview.png"
              "${PROJECT_SOURCE_DIR}/assets/playback/fullscreen.svg"
              "${PROJECT_SOURCE_DIR}/assets/playback/motion.svg"
              "${PROJECT_SOURCE_DIR}/assets/playback/motion_off.svg"
              "${PROJECT_SOURCE_DIR}/assets/playback/muted.svg"
              "${PROJECT_SOURCE_DIR}/assets/playback/next.svg"
              "${PROJECT_SOURCE_DIR}/assets/playback/note.svg"
              "${PROJECT_SOURCE_DIR}/assets/playback/one.svg"
              "${PROJECT_SOURCE_DIR}/assets/playback/output.svg"
              "${PROJECT_SOURCE_DIR}/assets/playback/pause.svg"
              "${PROJECT_SOURCE_DIR}/assets/playback/play.svg"
              "${PROJECT_SOURCE_DIR}/assets/playback/previous.svg"
              "${PROJECT_SOURCE_DIR}/assets/playback/queue.svg"
              "${PROJECT_SOURCE_DIR}/assets/playback/repeat.svg"
              "${PROJECT_SOURCE_DIR}/assets/playback/shuffle.svg"
              "${PROJECT_SOURCE_DIR}/assets/playback/speaker.svg"
              "${PROJECT_SOURCE_DIR}/assets/playback/stop.svg"
              "${PROJECT_SOURCE_DIR}/assets/playback/heart.svg"
              "${PROJECT_SOURCE_DIR}/assets/playback/saved.svg"
              "${PROJECT_SOURCE_DIR}/assets/playback/back.svg"
              "${PROJECT_SOURCE_DIR}/assets/playback/lyrics.svg"
              "${PROJECT_SOURCE_DIR}/assets/playback/source.svg"
              "${PROJECT_SOURCE_DIR}/assets/playback/line.svg"
              "${PROJECT_SOURCE_DIR}/assets/playback/cover.svg"
              "${PROJECT_SOURCE_DIR}/assets/playback/warning.svg")
    toneferry_enable_warnings(toneferry_desktop_local_playback)
    set_target_properties(toneferry_desktop_local_playback PROPERTIES AUTOMOC OFF AUTOUIC OFF)
endif()

if(TONEFERRY_BUILD_DESKTOP)
    if(TARGET toneferry_desktop_local_playback)
        set(bundled_provider "${PROJECT_SOURCE_DIR}/plugins/local_file/local-provider.toneplugin")
        if(CMAKE_BUILD_TYPE STREQUAL "Release" AND NOT TONEFERRY_OFFICIAL_PROVIDER AND
           ((NOT TONEFERRY_LOCAL_PROVIDER_ARCHIVE AND NOT TONEFERRY_LOCAL_PROVIDER_PUBLIC_KEY)
            OR TONEFERRY_LOCAL_PROVIDER_ARCHIVE STREQUAL bundled_provider))
            set(TONEFERRY_LOCAL_PROVIDER_ARCHIVE "${bundled_provider}" CACHE FILEPATH "Signed local provider" FORCE)
            include(tone_ferry_official_provider)
        endif()
        set(TONEFERRY_LOCAL_PROVIDER_ARCHIVE "" CACHE FILEPATH "Signed official local provider ZIP to install")
        set(TONEFERRY_LOCAL_PROVIDER_PUBLIC_KEY "" CACHE STRING "Pinned Ed25519 public key as 64 hexadecimal digits")
        if(TONEFERRY_LOCAL_PROVIDER_ARCHIVE OR TONEFERRY_LOCAL_PROVIDER_PUBLIC_KEY)
            string(LENGTH "${TONEFERRY_LOCAL_PROVIDER_PUBLIC_KEY}" key_length)
            if(NOT EXISTS "${TONEFERRY_LOCAL_PROVIDER_ARCHIVE}" OR IS_DIRECTORY "${TONEFERRY_LOCAL_PROVIDER_ARCHIVE}"
               OR NOT key_length EQUAL 64 OR NOT TONEFERRY_LOCAL_PROVIDER_PUBLIC_KEY MATCHES "^[0-9A-Fa-f]+$")
                message(FATAL_ERROR "Set both TONEFERRY_LOCAL_PROVIDER_ARCHIVE (signed ZIP) and a 64-digit TONEFERRY_LOCAL_PROVIDER_PUBLIC_KEY.")
            endif()
        endif()
        include(GNUInstallDirs)
        set(provider_dir "${CMAKE_INSTALL_DATADIR}/toneferry/plugins/local-file")
        file(RELATIVE_PATH provider_relative_dir "${CMAKE_INSTALL_FULL_BINDIR}"
            "${CMAKE_INSTALL_FULL_DATADIR}/toneferry/plugins/local-file")
        add_library(toneferry_desktop_provider STATIC services/local_provider_package.cpp)
        target_sources(toneferry_desktop_provider PUBLIC FILE_SET CXX_MODULES FILES services/local_provider_package.cppm)
        target_compile_definitions(toneferry_desktop_provider PRIVATE
            "TONE_FERRY_PROVIDER_DIRECTORY=\"${provider_relative_dir}\"")
        target_link_libraries(toneferry_desktop_provider PUBLIC toneferry::core_plugin
            PRIVATE toneferry::core_data toneferry::quickjs_adapter)
        toneferry_enable_warnings(toneferry_desktop_provider)
        set_target_properties(toneferry_desktop_provider PROPERTIES AUTOMOC OFF AUTOUIC OFF)

        qt_add_executable(toneferry_desktop app/local_playback_main.cpp)
        find_package(Qt6LinguistTools QUIET)
        if(TARGET Qt6::lrelease)
            qt_add_translations(toneferry_desktop
                TS_FILES translations/toneferry_zh_CN.ts
                RESOURCE_PREFIX "/i18n"
                IMMEDIATE)
            set_property(TARGET toneferry_desktop PROPERTY TONEFERRY_ZH_CATALOG
                "${CMAKE_CURRENT_BINARY_DIR}/toneferry_zh_CN.qm")
        endif()
        target_link_libraries(toneferry_desktop PRIVATE
            toneferry_desktop_local_playback toneferry_desktop_provider toneferry_arch_instance_lock
            toneferry_arch_instance_bus toneferry_arch_local_file_host toneferry_arch_media_control Qt6::Widgets)
        if(TONEFERRY_DESKTOP_PIPEWIRE)
            target_link_libraries(toneferry_desktop PRIVATE toneferry_arch_pipewire_output)
            target_compile_definitions(toneferry_desktop PRIVATE TONE_FERRY_DESKTOP_PIPEWIRE)
        else()
            target_link_libraries(toneferry_desktop PRIVATE toneferry_arch_qt_audio_output)
            if(TARGET toneferry_arch_wslg_audio_output)
                target_link_libraries(toneferry_desktop PRIVATE toneferry_arch_wslg_audio_output)
                target_compile_definitions(toneferry_desktop PRIVATE TONE_FERRY_WSLG_AUDIO)
            endif()
        endif()
        target_compile_definitions(toneferry_desktop PRIVATE TONE_FERRY_VERSION="${PROJECT_VERSION}")
        configure_file(app/toneferry.desktop.in "${CMAKE_CURRENT_BINARY_DIR}/${TONEFERRY_APPLICATION_ID}.desktop" @ONLY)
        install(FILES "${CMAKE_CURRENT_BINARY_DIR}/${TONEFERRY_APPLICATION_ID}.desktop"
            DESTINATION "${CMAKE_INSTALL_DATADIR}/applications" COMPONENT ToneFerryDesktop)
        # en: Keep unused Qt Multimedia interface libraries out of the launcher's direct ELF dependencies.
        # zh_CN: Qt Multimedia 接口传递的未使用库不应成为启动程序的直接 ELF 依赖。
        if(CMAKE_SYSTEM_NAME STREQUAL "Linux")
            target_link_options(toneferry_desktop PRIVATE "LINKER:--as-needed")
        endif()
        add_dependencies(toneferry_desktop toneferry_quickjs_startup_worker)
        install(TARGETS toneferry_desktop toneferry_quickjs_startup_worker
            RUNTIME DESTINATION "${CMAKE_INSTALL_BINDIR}" COMPONENT ToneFerryDesktop)
        # A relative link keeps the command, legacy launcher and sibling Worker together under DESTDIR.
        file(CREATE_LINK toneferry_desktop "${CMAKE_CURRENT_BINARY_DIR}/toneferry" SYMBOLIC)
        install(PROGRAMS "${CMAKE_CURRENT_BINARY_DIR}/toneferry"
            DESTINATION "${CMAKE_INSTALL_BINDIR}" COMPONENT ToneFerryDesktop)
        target_compile_definitions(toneferry_desktop PRIVATE
            "TONE_FERRY_PROVIDER_PUBLIC_KEY=\"${TONEFERRY_LOCAL_PROVIDER_PUBLIC_KEY}\"")
        set(sample_file "${PROJECT_SOURCE_DIR}/assets/audio/sample.flac")
        qt_add_resources(toneferry_desktop toneferry_desktop_sample
            PREFIX "/toneferry" BASE "${PROJECT_SOURCE_DIR}/assets/audio" FILES "${sample_file}")
        if(TONEFERRY_LOCAL_PROVIDER_ARCHIVE)
            # en: Stage only bytes authenticated by Core, keeping previous build inputs out of the next install.
            # zh_CN: 仅暂存 Core 验签成功的字节，避免上次构建的包混入本次安装。
            add_executable(toneferry_stage_local_provider "${PROJECT_SOURCE_DIR}/tools/stage_local_provider.cpp")
            target_link_libraries(toneferry_stage_local_provider PRIVATE toneferry_desktop_provider PkgConfig::TONEFERRY_SODIUM)
            toneferry_enable_warnings(toneferry_stage_local_provider)
            set_target_properties(toneferry_stage_local_provider PROPERTIES AUTOMOC OFF AUTOUIC OFF)
            set(provider_stage "${CMAKE_CURRENT_BINARY_DIR}/provider-stage/$<CONFIG>")
            add_custom_target(toneferry_local_provider
                COMMAND "${CMAKE_COMMAND}" -E rm -rf "${provider_stage}"
                COMMAND toneferry_stage_local_provider "${TONEFERRY_LOCAL_PROVIDER_ARCHIVE}"
                    "${TONEFERRY_LOCAL_PROVIDER_PUBLIC_KEY}" "${provider_stage}"
                VERBATIM)
            add_dependencies(toneferry_desktop toneferry_local_provider)
            if(CMAKE_BUILD_TYPE STREQUAL "Release" AND CMAKE_RUNTIME_OUTPUT_DIRECTORY STREQUAL PROJECT_BINARY_DIR
               AND CMAKE_INSTALL_BINDIR STREQUAL "bin" AND CMAKE_INSTALL_DATADIR STREQUAL "share")
                set_target_properties(toneferry_desktop PROPERTIES RUNTIME_OUTPUT_DIRECTORY "${PROJECT_BINARY_DIR}/bin")
                add_custom_target(toneferry_deploy_provider
                    COMMAND "${CMAKE_COMMAND}" "-Dstage=${provider_stage}" "-Dprefix=${PROJECT_BINARY_DIR}"
                        "-Dworker=$<TARGET_FILE:toneferry_quickjs_startup_worker>"
                        -P "${PROJECT_SOURCE_DIR}/cmake/deploy_local_provider.cmake"
                    VERBATIM)
                add_dependencies(toneferry_deploy_provider toneferry_local_provider toneferry_quickjs_startup_worker)
                add_dependencies(toneferry_desktop toneferry_deploy_provider)
            endif()
            install(DIRECTORY "${provider_stage}/" DESTINATION "${provider_dir}" COMPONENT ToneFerryDesktop)
        endif()
    else()
        qt_add_executable(toneferry_desktop app/desktop_main.cpp)
        target_link_libraries(toneferry_desktop PRIVATE toneferry_desktop_shell toneferry_smoke_session Qt6::Widgets)
    endif()
    toneferry_enable_warnings(toneferry_desktop)
    set_target_properties(toneferry_desktop PROPERTIES CXX_SCAN_FOR_MODULES ON AUTOMOC OFF AUTOUIC OFF)
endif()
