add_library(toneferry_test_support STATIC mock_byte_stream.cpp mock_audio_output.cpp)
target_sources(toneferry_test_support PUBLIC FILE_SET CXX_MODULES FILES domain_probe.cppm)
target_include_directories(toneferry_test_support PUBLIC "${CMAKE_CURRENT_SOURCE_DIR}")
# Public fixture headers also use Catch2 and the signed plugin package dependencies.
target_link_libraries(toneferry_test_support PUBLIC toneferry::core_audio
    INTERFACE toneferry::core_plugin Catch2::Catch2 PkgConfig::TONEFERRY_SODIUM PkgConfig::TONEFERRY_ZIP)
toneferry_enable_warnings(toneferry_test_support)

if(TONEFERRY_BUILD_QUICKJS_ADAPTER)
    add_executable(toneferry_quickjs_blocking_worker_fixture quickjs_blocking_worker.cpp)
    target_link_libraries(toneferry_quickjs_blocking_worker_fixture PRIVATE toneferry_quickjs_worker_main Threads::Threads)
    target_link_options(toneferry_quickjs_blocking_worker_fixture PRIVATE "LINKER:--wrap=JS_NewContext")
    toneferry_enable_warnings(toneferry_quickjs_blocking_worker_fixture)
endif()
