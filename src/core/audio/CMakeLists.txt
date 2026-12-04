add_library(toneferry_core_audio STATIC
    src/audio_clock.cpp
    src/null_audio_output.cpp
    src/output_pump.cpp
    src/pcm_ring_buffer.cpp
)
add_library(toneferry::core_audio ALIAS toneferry_core_audio)
target_link_libraries(toneferry_core_audio PUBLIC toneferry::core_domain)
toneferry_enable_warnings(toneferry_core_audio)

if(TONEFERRY_BUILD_SAMPLE_PREVIEW)
    find_package(PkgConfig REQUIRED)
    pkg_check_modules(TONEFERRY_FFMPEG REQUIRED IMPORTED_TARGET
        "libavformat>=59.16.100" "libavcodec>=59.24.100" "libavutil>=57.24.100")
    add_library(toneferry_sample_decoder STATIC src/sample_decoder.cpp)
    target_link_libraries(toneferry_sample_decoder PUBLIC toneferry::core_audio PRIVATE PkgConfig::TONEFERRY_FFMPEG)
    toneferry_enable_warnings(toneferry_sample_decoder)
endif()
