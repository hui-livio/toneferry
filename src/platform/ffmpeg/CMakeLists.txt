if(NOT WIN32)
    toneferry_require_modules(TONEFERRY_FFMPEG ffmpeg
        "libavformat>=59.16.100" "libavcodec>=59.24.100" "libavutil>=57.24.100" "libswresample>=4.5.100")
    add_library(toneferry_ffmpeg ALIAS PkgConfig::TONEFERRY_FFMPEG)
endif()

add_library(toneferry_platform_ffmpeg STATIC src/local_flac_decoder.cpp src/local_flac_output.cpp)
target_sources(toneferry_platform_ffmpeg PUBLIC FILE_SET CXX_MODULES FILES local_flac_decoder.cppm)
target_link_libraries(toneferry_platform_ffmpeg PUBLIC toneferry::core_audio PRIVATE toneferry_ffmpeg)
toneferry_enable_warnings(toneferry_platform_ffmpeg)
