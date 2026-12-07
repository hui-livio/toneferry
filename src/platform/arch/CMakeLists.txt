if(CMAKE_SYSTEM_NAME STREQUAL "Linux")
    add_library(toneferry_arch_local_file_host STATIC src/local_file_host.cpp)
    target_sources(toneferry_arch_local_file_host PUBLIC FILE_SET CXX_MODULES FILES local_file_host.cppm)
    target_link_libraries(toneferry_arch_local_file_host PUBLIC toneferry::core_plugin PRIVATE Threads::Threads)
    toneferry_enable_warnings(toneferry_arch_local_file_host)
endif()

if(TONEFERRY_BUILD_QT_AUDIO_OUTPUT)
    add_library(toneferry_arch_qt_audio_output STATIC src/qt_audio_output.cpp)
    target_sources(toneferry_arch_qt_audio_output PUBLIC FILE_SET CXX_MODULES FILES
        qt_audio_output.cppm detail/qt_output_buffer.cppm)
    target_link_libraries(toneferry_arch_qt_audio_output PUBLIC toneferry::core_audio PRIVATE Qt6::Multimedia)
    if(CMAKE_SYSTEM_NAME STREQUAL "Linux")
        target_link_libraries(toneferry_arch_qt_audio_output PRIVATE Qt6::MultimediaPrivate)
    endif()
    toneferry_enable_warnings(toneferry_arch_qt_audio_output)
endif()

if(TONEFERRY_BUILD_SAMPLE_PREVIEW)
    add_library(toneferry_platform_arch_sample_playback STATIC src/sample_playback.cpp)
    target_sources(toneferry_platform_arch_sample_playback PUBLIC FILE_SET CXX_MODULES FILES sample_playback.cppm)
    target_link_libraries(toneferry_platform_arch_sample_playback
        PUBLIC toneferry_sample_decoder
        PRIVATE Qt6::Multimedia Qt6::Concurrent)
    toneferry_enable_warnings(toneferry_platform_arch_sample_playback)
endif()

if(TONEFERRY_BUILD_DESKTOP AND TARGET toneferry_quickjs_adapter AND TARGET toneferry_platform_ffmpeg
   AND TARGET toneferry_arch_qt_audio_output)
    add_library(toneferry_arch_local_playback_session STATIC src/local_playback_session.cpp)
    target_sources(toneferry_arch_local_playback_session PUBLIC FILE_SET CXX_MODULES FILES local_playback_session.cppm)
    target_link_libraries(toneferry_arch_local_playback_session PUBLIC toneferry::core_application toneferry::core_plugin
        PRIVATE toneferry::quickjs_adapter toneferry_platform_ffmpeg toneferry_arch_local_file_host)
    toneferry_enable_warnings(toneferry_arch_local_playback_session)
endif()
