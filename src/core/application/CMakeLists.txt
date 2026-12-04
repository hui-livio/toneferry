add_library(toneferry_core_application STATIC
    src/host_operation_log.cpp
    src/composition_root.cpp
    src/initial_source_selection.cpp
    src/player_contract.cpp
)
add_library(toneferry::core_application ALIAS toneferry_core_application)
target_link_libraries(toneferry_core_application PUBLIC toneferry::core_audio)
toneferry_enable_warnings(toneferry_core_application)
