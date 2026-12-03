if(NOT CMAKE_SYSTEM_NAME STREQUAL "Linux")
    message(FATAL_ERROR "The QuickJS startup adapter currently requires Linux.")
endif()
include(CheckCXXSymbolExists)
check_cxx_symbol_exists(posix_spawn_file_actions_addclosefrom_np "spawn.h" TONEFERRY_HAVE_SPAWN_CLOSEFROM)
if(NOT TONEFERRY_HAVE_SPAWN_CLOSEFROM)
    message(FATAL_ERROR "The QuickJS startup adapter requires posix_spawn_file_actions_addclosefrom_np (glibc 2.34+).")
endif()
find_package(qjs CONFIG REQUIRED)
add_library(toneferry_quickjs_adapter STATIC
    src/official_plugin_startup.cpp
    src/startup_process.cpp
)
add_library(toneferry::quickjs_adapter ALIAS toneferry_quickjs_adapter)
target_link_libraries(toneferry_quickjs_adapter PUBLIC toneferry::core_plugin PRIVATE Threads::Threads)
toneferry_enable_warnings(toneferry_quickjs_adapter)

# Share the real worker entry point with the fault-injection executable in tests/support.
add_library(toneferry_quickjs_worker_main OBJECT src/startup_worker.cpp src/startup_runtime.cpp)
target_link_libraries(toneferry_quickjs_worker_main PUBLIC toneferry::core_plugin qjs)
toneferry_enable_warnings(toneferry_quickjs_worker_main)

add_executable(toneferry_quickjs_startup_worker)
target_link_libraries(toneferry_quickjs_startup_worker PRIVATE toneferry_quickjs_worker_main)
