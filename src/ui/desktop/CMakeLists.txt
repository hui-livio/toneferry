if(TONEFERRY_BUILD_SAMPLE_PREVIEW)
    add_executable(toneferry_sample_preview app/sample_preview_main.cpp)
    target_link_libraries(toneferry_sample_preview PRIVATE
        toneferry_platform_arch_sample_playback toneferry_sample_resource Qt6::Widgets)
    toneferry_enable_warnings(toneferry_sample_preview)
endif()

if(TONEFERRY_BUILD_DESKTOP)
    qt_standard_project_setup(REQUIRES 6.8)
    qt_add_library(toneferry_desktop_shell STATIC view/desktop_shell.cpp)
    target_sources(toneferry_desktop_shell PUBLIC FILE_SET CXX_MODULES FILES view/desktop_shell.cppm)
    target_link_libraries(toneferry_desktop_shell PUBLIC toneferry::core_application PRIVATE Qt6::Widgets)
    toneferry_enable_warnings(toneferry_desktop_shell)

    set_target_properties(toneferry_desktop_shell PROPERTIES CXX_SCAN_FOR_MODULES ON AUTOMOC OFF AUTOUIC OFF)
endif()

if(TARGET toneferry_arch_local_playback_session)
    add_library(toneferry_desktop_local_playback STATIC
        view/local_playback.cpp view/local_playback_controls.cpp view/playback_workspace.cpp view/playback_settings.cpp
        view/playback_stage.cpp view/playback_queue.cpp view/playback_library.cpp
        view/home_page.cpp view/playback_bar.cpp view/transport.cpp)
    target_sources(toneferry_desktop_local_playback
        PUBLIC FILE_SET CXX_MODULES FILES view/local_playback.cppm
            view_model/playback_view_model.cppm view_model/local_routes.cppm services/playback_service.cppm
            services/local_library_service.cppm)
    target_link_libraries(toneferry_desktop_local_playback PUBLIC toneferry_arch_local_playback_session
        PRIVATE Qt6::Widgets)
    target_sources(toneferry_desktop_local_playback PRIVATE FILE_SET view_components TYPE CXX_MODULES FILES
        view/view_types.cppm view/view_support.cppm view/playback_workspace.cppm view/home_page.cppm view/playback_bar.cppm
        view/playback_stage.cppm view/playback_settings.cppm view/playback_library.cppm view/playback_queue.cppm
        view/transport.cppm)
    find_package(FluentQt 1.13.3 CONFIG QUIET GLOBAL)
    if(NOT TARGET FluentQt::FluentQt)
        message(FATAL_ERROR "Fluent-Qt 1.13.3 SDK required. On Arch Linux run: ./scripts/install_arch_deps.sh --fluent")
    endif()
    target_link_libraries(toneferry_desktop_local_playback PRIVATE FluentQt::FluentQt)
    qt_add_resources(toneferry_desktop_local_playback toneferry_desktop_design
        PREFIX "/toneferry" BASE "${PROJECT_SOURCE_DIR}"
        FILES "${PROJECT_SOURCE_DIR}/design/tokens/toneferry-tokens.json"
              "${PROJECT_SOURCE_DIR}/assets/branding/toneferry-icon-preview.png")
    toneferry_enable_warnings(toneferry_desktop_local_playback)
    set_target_properties(toneferry_desktop_local_playback PROPERTIES AUTOMOC OFF AUTOUIC OFF)
endif()

if(TONEFERRY_BUILD_DESKTOP)
    if(TARGET toneferry_desktop_local_playback)
        set(TONEFERRY_LOCAL_PROVIDER_ARCHIVE "" CACHE FILEPATH "Signed official local provider ZIP for the desktop Alpha")
        set(TONEFERRY_LOCAL_PROVIDER_PUBLIC_KEY "" CACHE STRING "Pinned Ed25519 public key as 64 hexadecimal digits")
        if(TONEFERRY_LOCAL_PROVIDER_ARCHIVE OR TONEFERRY_LOCAL_PROVIDER_PUBLIC_KEY)
            string(LENGTH "${TONEFERRY_LOCAL_PROVIDER_PUBLIC_KEY}" key_length)
            if(NOT EXISTS "${TONEFERRY_LOCAL_PROVIDER_ARCHIVE}" OR IS_DIRECTORY "${TONEFERRY_LOCAL_PROVIDER_ARCHIVE}"
               OR NOT key_length EQUAL 64 OR NOT TONEFERRY_LOCAL_PROVIDER_PUBLIC_KEY MATCHES "^[0-9A-Fa-f]+$")
                message(FATAL_ERROR "Set both TONEFERRY_LOCAL_PROVIDER_ARCHIVE (signed ZIP) and a 64-digit TONEFERRY_LOCAL_PROVIDER_PUBLIC_KEY.")
            endif()
        endif()
        qt_add_executable(toneferry_desktop app/local_playback_main.cpp)
        target_link_libraries(toneferry_desktop PRIVATE
            toneferry_desktop_local_playback toneferry_arch_qt_audio_output toneferry_arch_instance_lock Qt6::Widgets)
        # en: Keep unused Qt Multimedia interface libraries out of the launcher's direct ELF dependencies.
        # zh_CN: Qt Multimedia 接口传递的未使用库不应成为启动程序的直接 ELF 依赖。
        if(CMAKE_SYSTEM_NAME STREQUAL "Linux")
            target_link_options(toneferry_desktop PRIVATE "LINKER:--as-needed")
        endif()
        add_dependencies(toneferry_desktop toneferry_quickjs_startup_worker)
        include(GNUInstallDirs)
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
            set_source_files_properties("${TONEFERRY_LOCAL_PROVIDER_ARCHIVE}" PROPERTIES QT_RESOURCE_ALIAS "local-provider.zip")
            qt_add_resources(toneferry_desktop toneferry_local_provider
                PREFIX "/toneferry" FILES "${TONEFERRY_LOCAL_PROVIDER_ARCHIVE}")
        endif()
    else()
        qt_add_executable(toneferry_desktop app/desktop_main.cpp)
        target_link_libraries(toneferry_desktop PRIVATE toneferry_desktop_shell toneferry_smoke_session Qt6::Widgets)
    endif()
    toneferry_enable_warnings(toneferry_desktop)
    set_target_properties(toneferry_desktop PROPERTIES CXX_SCAN_FOR_MODULES ON AUTOMOC OFF AUTOUIC OFF)
endif()
