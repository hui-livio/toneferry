if(CMAKE_SYSTEM_NAME STREQUAL "Linux")
    add_library(toneferry_arch_local_file_host STATIC src/local_file_host.cpp)
    target_sources(toneferry_arch_local_file_host PUBLIC FILE_SET CXX_MODULES FILES local_file_host.cppm)
    target_link_libraries(toneferry_arch_local_file_host PUBLIC toneferry::core_plugin PRIVATE Threads::Threads)
    toneferry_enable_warnings(toneferry_arch_local_file_host)
endif()

if(TONEFERRY_BUILD_SAMPLE_PREVIEW)
    add_library(toneferry_platform_arch_sample_playback STATIC src/sample_playback.cpp)
    target_sources(toneferry_platform_arch_sample_playback PUBLIC FILE_SET CXX_MODULES FILES sample_playback.cppm)
    target_link_libraries(toneferry_platform_arch_sample_playback
        PUBLIC toneferry_sample_decoder
        PRIVATE Qt6::Multimedia Qt6::Concurrent)
    toneferry_enable_warnings(toneferry_platform_arch_sample_playback)
endif()
