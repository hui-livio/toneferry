add_library(toneferry_core_application STATIC
    src/execution_workers.cpp
    src/host_operation_log.cpp
    src/composition_root.cpp
    src/initial_source_selection.cpp
    src/lyrics.cpp
    src/playback_commands.cpp
    src/player_contract.cpp
    src/player_events.cpp
    src/player_output.cpp
)
target_sources(toneferry_core_application PUBLIC FILE_SET CXX_MODULES FILES
    application.cppm composition_root.cppm execution_domain.cppm host_operation_log.cppm
    initial_source_selection.cppm lyrics.cppm playback_checkpoint.cppm playback_commands.cppm player_contract.cppm
    plugin_application_service.cppm
    PRIVATE FILE_SET player_modules TYPE CXX_MODULES FILES player_transitions.cppm)
add_library(toneferry::core_application ALIAS toneferry_core_application)
target_link_libraries(toneferry_core_application PUBLIC toneferry::core_audio PRIVATE Threads::Threads)
toneferry_enable_warnings(toneferry_core_application)
