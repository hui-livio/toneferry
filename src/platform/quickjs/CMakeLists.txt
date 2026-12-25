if(NOT CMAKE_SYSTEM_NAME STREQUAL "Linux")
    message(FATAL_ERROR "The QuickJS startup adapter currently requires Linux.")
endif()
include(CheckCXXSymbolExists)
check_cxx_symbol_exists(posix_spawn_file_actions_addclosefrom_np "spawn.h" TONEFERRY_HAVE_SPAWN_CLOSEFROM)
if(NOT TONEFERRY_HAVE_SPAWN_CLOSEFROM)
    toneferry_missing_dependency("The QuickJS startup adapter requires posix_spawn_file_actions_addclosefrom_np (glibc 2.34+)." glibc)
endif()
find_package(qjs CONFIG QUIET)
if(NOT qjs_FOUND OR NOT TARGET qjs)
    toneferry_missing_dependency("QuickJS-NG 0.18.0 (qjsConfig.cmake) is required." quickjs-ng)
endif()

# Arch can upgrade the headers and shared library independently of the plugin contract.
# Recheck on every configure, even when the package directory did not change.
if(NOT CMAKE_CROSSCOMPILING OR CMAKE_CROSSCOMPILING_EMULATOR)
    try_run(qjs_status qjs_compiled
        SOURCE_FROM_CONTENT qjs_version.cpp [=[
            #include <quickjs.h>
            #include <cstdio>
            int main()
            {
                std::printf("headers %d.%d.%d%s, library %s", QJS_VERSION_MAJOR, QJS_VERSION_MINOR,
                            QJS_VERSION_PATCH, QJS_VERSION_SUFFIX, JS_GetVersion());
            }
        ]=]
        NO_CACHE LINK_LIBRARIES qjs
        COMPILE_OUTPUT_VARIABLE qjs_build_log RUN_OUTPUT_VARIABLE qjs_versions)
    if(NOT qjs_compiled)
        toneferry_missing_dependency("Cannot build the QuickJS-NG 0.18.0 version probe:\n${qjs_build_log}" quickjs-ng)
    endif()
    if(NOT qjs_status STREQUAL "0" OR NOT qjs_versions STREQUAL "headers 0.18.0, library 0.18.0")
        message(FATAL_ERROR "ToneFerry requires QuickJS-NG 0.18.0 exactly. Detected: ${qjs_versions} "
            "(probe status: ${qjs_status}). Check the system package with:\n  pacman -Q quickjs-ng")
    endif()
endif()
# Only wire types are shared with the adapter; the JS runtime stays in the worker.
add_library(toneferry_quickjs_protocol STATIC)
target_sources(toneferry_quickjs_protocol PUBLIC FILE_SET CXX_MODULES FILES detail/startup_protocol.cppm)
target_link_libraries(toneferry_quickjs_protocol PUBLIC toneferry::core_plugin)
toneferry_enable_warnings(toneferry_quickjs_protocol)

add_library(toneferry_quickjs_adapter STATIC
    src/official_plugin_startup.cpp
    src/local_provider_session.cpp
    src/startup_process.cpp
)
target_sources(toneferry_quickjs_adapter
    PUBLIC FILE_SET CXX_MODULES FILES quickjs.cppm storage_types.cppm
    PRIVATE FILE_SET internal_modules TYPE CXX_MODULES FILES
        detail/startup_process.cppm
        detail/worker_channel.cppm
        detail/worker_session.cppm
        detail/host_reply.cppm
        detail/session_storage.cppm)
add_library(toneferry::quickjs_adapter ALIAS toneferry_quickjs_adapter)
target_link_libraries(toneferry_quickjs_adapter PUBLIC toneferry::core_plugin PRIVATE toneferry_quickjs_protocol Threads::Threads)
toneferry_enable_warnings(toneferry_quickjs_adapter)

# Share the real worker entry point with the fault-injection executable in tests/support.
add_library(toneferry_quickjs_worker_main OBJECT src/startup_worker.cpp src/startup_runtime.cpp src/runtime_media.cpp)
target_sources(toneferry_quickjs_worker_main PRIVATE FILE_SET CXX_MODULES FILES detail/worker_module.cppm detail/worker.cppm detail/runtime_state.cppm)
target_link_libraries(toneferry_quickjs_worker_main PRIVATE toneferry_quickjs_protocol PUBLIC toneferry::core_plugin qjs)
toneferry_enable_warnings(toneferry_quickjs_worker_main)

add_executable(toneferry_quickjs_startup_worker)
target_link_libraries(toneferry_quickjs_startup_worker PRIVATE toneferry_quickjs_worker_main)
