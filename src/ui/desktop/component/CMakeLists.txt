add_library(toneferry_desktop_components STATIC
    view_support.cpp route_navigation.cpp playback_workspace.cpp playback_bar.cpp transport.cpp)
target_sources(toneferry_desktop_components PUBLIC FILE_SET CXX_MODULES FILES
    view_types.cppm view_support.cppm route_navigation.cppm playback_workspace.cppm playback_bar.cppm transport.cppm)
target_link_libraries(toneferry_desktop_components PUBLIC toneferry_desktop_models
    PRIVATE Qt6::Widgets FluentQt::FluentQt)
toneferry_enable_warnings(toneferry_desktop_components)
set_target_properties(toneferry_desktop_components PROPERTIES AUTOMOC OFF AUTOUIC OFF)
