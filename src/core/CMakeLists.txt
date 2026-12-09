add_subdirectory(domain)
add_subdirectory(audio)
add_subdirectory(application)
add_subdirectory(plugin)

if(CMAKE_SYSTEM_NAME STREQUAL "Linux")
    add_subdirectory(data)
endif()
