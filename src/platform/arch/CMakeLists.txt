if(CMAKE_SYSTEM_NAME STREQUAL "Linux")
    add_library(toneferry_arch_instance_lock STATIC src/instance_lock.cpp)
    target_sources(toneferry_arch_instance_lock PUBLIC FILE_SET CXX_MODULES FILES instance_lock.cppm)
    target_link_libraries(toneferry_arch_instance_lock PUBLIC toneferry::core_domain)
    toneferry_enable_warnings(toneferry_arch_instance_lock)

    add_library(toneferry_arch_local_file_host STATIC src/local_file_host.cpp)
    target_sources(toneferry_arch_local_file_host PUBLIC FILE_SET CXX_MODULES FILES local_file_host.cppm)
    target_link_libraries(toneferry_arch_local_file_host
        PUBLIC toneferry::core_plugin toneferry::core_data
        PRIVATE Threads::Threads PkgConfig::TONEFERRY_SODIUM)
    toneferry_enable_warnings(toneferry_arch_local_file_host)
endif()

if(TARGET toneferry_arch_local_file_host AND TARGET toneferry_platform_ffmpeg)
    add_library(toneferry_arch_local_lyrics STATIC src/local_lyrics.cpp src/local_lyrics_cache.cpp)
    target_sources(toneferry_arch_local_lyrics PUBLIC FILE_SET CXX_MODULES FILES local_lyrics.cppm local_lyrics_cache.cppm)
    target_link_libraries(toneferry_arch_local_lyrics PUBLIC toneferry::core_application toneferry::core_plugin
        PRIVATE toneferry_platform_ffmpeg)
    toneferry_enable_warnings(toneferry_arch_local_lyrics)
endif()

if(TONEFERRY_BUILD_QT_AUDIO_OUTPUT OR TONEFERRY_DESKTOP_PIPEWIRE)
    add_library(toneferry_arch_output_buffer STATIC)
    target_sources(toneferry_arch_output_buffer PUBLIC FILE_SET CXX_MODULES FILES detail/qt_output_buffer.cppm)
    target_link_libraries(toneferry_arch_output_buffer PUBLIC toneferry::core_audio)
    toneferry_enable_warnings(toneferry_arch_output_buffer)

    if(CMAKE_SYSTEM_NAME STREQUAL "Linux")
        toneferry_require_modules(TONEFERRY_PIPEWIRE libpipewire libpipewire-0.3)
        # en: These PipeWire calls do not rely on signed wraparound; keep the adapter's BMI compatible with Core.
        # zh_CN: 此处调用的 PipeWire 接口不依赖有符号溢出回绕；保持适配器与 Core 的 BMI 兼容。
        get_target_property(pipewire_options PkgConfig::TONEFERRY_PIPEWIRE INTERFACE_COMPILE_OPTIONS)
        if(pipewire_options)
            list(REMOVE_ITEM pipewire_options -fno-strict-overflow)
            set_property(TARGET PkgConfig::TONEFERRY_PIPEWIRE PROPERTY INTERFACE_COMPILE_OPTIONS "${pipewire_options}")
        endif()
    endif()
endif()

if(TONEFERRY_BUILD_QT_AUDIO_OUTPUT)
    add_library(toneferry_arch_qt_audio_output STATIC src/qt_audio_output.cpp)
    target_sources(toneferry_arch_qt_audio_output PUBLIC FILE_SET CXX_MODULES FILES
        qt_audio_output.cppm)
    target_link_libraries(toneferry_arch_qt_audio_output PUBLIC toneferry_arch_output_buffer PRIVATE Qt6::Multimedia)
    if(CMAKE_SYSTEM_NAME STREQUAL "Linux")
        target_link_libraries(toneferry_arch_qt_audio_output PRIVATE Qt6::MultimediaPrivate PkgConfig::TONEFERRY_PIPEWIRE)
    endif()
    toneferry_enable_warnings(toneferry_arch_qt_audio_output)
    if(CMAKE_SYSTEM_NAME STREQUAL "Linux" AND NOT TONEFERRY_DESKTOP_PIPEWIRE AND TONEFERRY_BUILD_DESKTOP)
        pkg_check_modules(TONEFERRY_PULSE QUIET IMPORTED_TARGET libpulse)
        if(TARGET PkgConfig::TONEFERRY_PULSE)
            add_library(toneferry_arch_wslg_audio_output STATIC src/wslg_audio_output.cpp)
            target_sources(toneferry_arch_wslg_audio_output PUBLIC FILE_SET CXX_MODULES FILES wslg_audio_output.cppm)
            target_link_libraries(toneferry_arch_wslg_audio_output PUBLIC toneferry_arch_output_buffer
                PRIVATE PkgConfig::TONEFERRY_PULSE)
            toneferry_enable_warnings(toneferry_arch_wslg_audio_output)
        endif()
    endif()
endif()

if(TONEFERRY_DESKTOP_PIPEWIRE)
    add_library(toneferry_arch_pipewire_output STATIC src/pipewire_audio_output.cpp)
    target_sources(toneferry_arch_pipewire_output PUBLIC FILE_SET CXX_MODULES FILES pipewire_audio_output.cppm)
    target_link_libraries(toneferry_arch_pipewire_output PUBLIC toneferry_arch_output_buffer
        PRIVATE PkgConfig::TONEFERRY_PIPEWIRE Threads::Threads)
    toneferry_enable_warnings(toneferry_arch_pipewire_output)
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
   AND (TARGET toneferry_arch_qt_audio_output OR TARGET toneferry_arch_pipewire_output))
    toneferry_require_package(Qt6 qt6-base 6.8 COMPONENTS DBus)
    add_library(toneferry_arch_instance_bus STATIC src/instance_bus.cpp)
    target_sources(toneferry_arch_instance_bus PUBLIC FILE_SET CXX_MODULES FILES instance_bus.cppm)
    target_compile_definitions(toneferry_arch_instance_bus PRIVATE TONE_FERRY_APPLICATION_ID="${TONEFERRY_APPLICATION_ID}")
    target_link_libraries(toneferry_arch_instance_bus PUBLIC toneferry::core_domain PRIVATE Qt6::DBus)
    toneferry_enable_warnings(toneferry_arch_instance_bus)

    add_library(toneferry_arch_mpris STATIC src/mpris.cpp)
    target_sources(toneferry_arch_mpris PUBLIC FILE_SET CXX_MODULES FILES mpris.cppm)
    target_compile_definitions(toneferry_arch_mpris PRIVATE TONE_FERRY_APPLICATION_ID="${TONEFERRY_APPLICATION_ID}")
    target_link_libraries(toneferry_arch_mpris PUBLIC toneferry::core_domain PRIVATE Qt6::DBus)
    toneferry_enable_warnings(toneferry_arch_mpris)

    add_library(toneferry_arch_local_playback_session STATIC src/local_playback_session.cpp
        src/local_playback_library.cpp src/local_playback_search.cpp src/local_playback_queue.cpp src/local_playback_transport.cpp)
    target_sources(toneferry_arch_local_playback_session
        PUBLIC FILE_SET CXX_MODULES FILES local_playback_session_module.cppm
            local_playback_session.cppm detail/database_call.cppm
        PRIVATE FILE_SET session_modules TYPE CXX_MODULES FILES detail/local_playback_state.cppm
            detail/local_playback_services.cppm)
    target_link_libraries(toneferry_arch_local_playback_session PUBLIC toneferry::core_application toneferry::core_plugin
        PRIVATE toneferry::core_data toneferry::quickjs_adapter toneferry_platform_ffmpeg toneferry_arch_local_file_host
            toneferry_arch_local_lyrics)
    toneferry_enable_warnings(toneferry_arch_local_playback_session)

    add_library(toneferry_arch_media_control STATIC)
    target_sources(toneferry_arch_media_control PUBLIC FILE_SET CXX_MODULES FILES media_control.cppm)
    target_link_libraries(toneferry_arch_media_control PUBLIC toneferry_arch_local_playback_session toneferry_arch_mpris)
    toneferry_enable_warnings(toneferry_arch_media_control)
endif()
