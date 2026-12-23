add_library(toneferry_desktop_pages STATIC
    home_page.cpp playback_settings.cpp settings_app_menu.cpp playback_library.cpp playback_queue.cpp playback_stage.cpp)
target_sources(toneferry_desktop_pages PUBLIC FILE_SET CXX_MODULES FILES
    home_page.cppm playback_settings.cppm playback_library.cppm playback_queue.cppm playback_stage.cppm)
target_sources(toneferry_desktop_pages PRIVATE FILE_SET settings_internal TYPE CXX_MODULES FILES
    settings_app_menu.cppm settings_focus.cppm settings_theme_tile.cppm device_picker.cppm)
target_link_libraries(toneferry_desktop_pages PUBLIC toneferry_desktop_components
    PRIVATE Qt6::Widgets FluentQt::FluentQt)
toneferry_enable_warnings(toneferry_desktop_pages)
set_target_properties(toneferry_desktop_pages PROPERTIES AUTOMOC OFF AUTOUIC OFF)
