if(TONEFERRY_BUILD_SAMPLE_PREVIEW)
    add_executable(toneferry_sample_preview src/sample_preview_main.cpp)
    target_link_libraries(toneferry_sample_preview PRIVATE
        toneferry_platform_arch_sample_playback toneferry_sample_resource Qt6::Widgets)
    toneferry_enable_warnings(toneferry_sample_preview)
endif()

if(TONEFERRY_BUILD_DESKTOP)
    qt_standard_project_setup(REQUIRES 6.8)
    qt_add_library(toneferry_desktop_shell STATIC src/desktop_shell.cpp)
    target_sources(toneferry_desktop_shell PUBLIC FILE_SET CXX_MODULES FILES desktop_shell.cppm)
    target_link_libraries(toneferry_desktop_shell PUBLIC toneferry::core_application PRIVATE Qt6::Widgets)
    toneferry_enable_warnings(toneferry_desktop_shell)

    qt_add_executable(toneferry_desktop src/desktop_main.cpp)
    target_link_libraries(toneferry_desktop PRIVATE toneferry_desktop_shell toneferry_smoke_session Qt6::Widgets)
    toneferry_enable_warnings(toneferry_desktop)

    set_target_properties(toneferry_desktop_shell toneferry_desktop
        PROPERTIES CXX_SCAN_FOR_MODULES ON AUTOMOC OFF AUTOUIC OFF)
endif()
