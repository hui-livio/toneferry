add_library(toneferry_platform_arch_sample_playback STATIC src/sample_playback.cpp)
target_link_libraries(toneferry_platform_arch_sample_playback
    PUBLIC toneferry_sample_decoder Qt6::Multimedia
    PRIVATE Qt6::Concurrent)
toneferry_enable_warnings(toneferry_platform_arch_sample_playback)
