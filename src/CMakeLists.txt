add_subdirectory(core)

if(TONEFERRY_BUILD_QUICKJS_ADAPTER)
    add_subdirectory(platform/quickjs)
endif()
if(TONEFERRY_BUILD_SAMPLE_PREVIEW)
    add_subdirectory(platform/arch)
    add_subdirectory(ui/desktop)
endif()
