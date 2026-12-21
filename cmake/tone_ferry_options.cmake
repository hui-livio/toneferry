option(TONEFERRY_BUILD_TESTS "Build ToneFerry tests" ON)
option(TONEFERRY_BUILD_QUICKJS_ADAPTER "Build the opt-in QuickJS-NG official plugin startup adapter" OFF)
option(TONEFERRY_BUILD_FFMPEG_ADAPTER "Build the opt-in FFmpeg local stream decoder" OFF)
option(TONEFERRY_BUILD_QT_AUDIO_OUTPUT "Build the opt-in Qt Multimedia device output" OFF)
option(TONEFERRY_DESKTOP_PIPEWIRE "Use the experimental native PipeWire output in the Linux desktop" OFF)
option(TONEFERRY_BUILD_SAMPLE_PREVIEW "Build the opt-in Qt/FFmpeg bundled sample preview" OFF)
option(TONEFERRY_BUILD_DESKTOP "Build the opt-in Qt Widgets desktop shell" OFF)
option(TONEFERRY_REQUIRE_OFFLINE_ACCEPTANCE "Fail if FIRST-01 or LOCAL-01 is not wired" OFF)
option(TONEFERRY_ENABLE_SANITIZERS "Enable AddressSanitizer and UndefinedBehaviorSanitizer" OFF)
option(TONEFERRY_ENABLE_WARNINGS_AS_ERRORS "Treat compiler warnings as errors" ON)
option(TONEFERRY_EXPORT_DEPENDENCY_AUDIT "Export link metadata for the Core dependency check" OFF)

if(TONEFERRY_DESKTOP_PIPEWIRE AND NOT (CMAKE_SYSTEM_NAME STREQUAL "Linux" AND TONEFERRY_BUILD_DESKTOP
   AND TONEFERRY_BUILD_QT_AUDIO_OUTPUT AND TONEFERRY_BUILD_FFMPEG_ADAPTER AND TONEFERRY_BUILD_QUICKJS_ADAPTER))
    message(FATAL_ERROR "TONEFERRY_DESKTOP_PIPEWIRE requires the full Linux desktop preset (including Qt audio for comparison).")
endif()

if(TONEFERRY_REQUIRE_OFFLINE_ACCEPTANCE AND NOT TONEFERRY_BUILD_TESTS)
    message(FATAL_ERROR "TONEFERRY_REQUIRE_OFFLINE_ACCEPTANCE requires TONEFERRY_BUILD_TESTS=ON.")
endif()

if(TONEFERRY_ENABLE_SANITIZERS AND
   (TONEFERRY_CXX_MSVC_FRONTEND OR NOT CMAKE_CXX_COMPILER_ID MATCHES "^(GNU|Clang|AppleClang)$"))
    message(FATAL_ERROR
        "TONEFERRY_ENABLE_SANITIZERS enables combined ASan/UBSan with GNU-style GCC or Clang. "
        "MSVC-style drivers (including clang-cl) are not supported by this sanitizer configuration; "
        "use Debug/Release with -DTONEFERRY_ENABLE_SANITIZERS=OFF."
    )
endif()
