add_library(toneferry_core_audio STATIC
    src/audio_clock.cpp
    src/null_audio_output.cpp
    src/output_pump.cpp
    src/pcm_ring_buffer.cpp
)
target_sources(toneferry_core_audio PUBLIC FILE_SET CXX_MODULES FILES
    audio.cppm audio_output.cppm byte_stream.cppm audio_clock.cppm pcm_ring_buffer.cppm output_pump.cppm
    detail/output_state.cppm)
add_library(toneferry::core_audio ALIAS toneferry_core_audio)
target_link_libraries(toneferry_core_audio PUBLIC toneferry::core_domain)
toneferry_enable_warnings(toneferry_core_audio)

# GCC 16.0.1 on Ubuntu 26.04 crashes when optimizing memcpy imported from std.
if(CMAKE_CXX_COMPILER_ID STREQUAL "GNU" AND CMAKE_CXX_COMPILER_VERSION VERSION_EQUAL "16.0.1")
    set_property(SOURCE src/pcm_ring_buffer.cpp APPEND PROPERTY COMPILE_OPTIONS -fno-builtin-memcpy)
endif()

if(TONEFERRY_BUILD_SAMPLE_PREVIEW)
    if(NOT WIN32)
        toneferry_require_modules(TONEFERRY_FFMPEG ffmpeg
            "libavformat>=59.16.100" "libavcodec>=59.24.100" "libavutil>=57.24.100")
        add_library(toneferry_ffmpeg ALIAS PkgConfig::TONEFERRY_FFMPEG)
    endif()
    add_library(toneferry_sample_decoder STATIC src/sample_decoder.cpp)
    target_sources(toneferry_sample_decoder PUBLIC FILE_SET CXX_MODULES FILES sample_decoder.cppm)
    target_link_libraries(toneferry_sample_decoder PUBLIC toneferry::core_audio PRIVATE toneferry_ffmpeg)
    toneferry_enable_warnings(toneferry_sample_decoder)
endif()
