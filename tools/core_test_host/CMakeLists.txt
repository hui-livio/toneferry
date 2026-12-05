add_library(toneferry_memory_stream_fixture STATIC ../../tests/support/mock_byte_stream.cpp)
target_sources(toneferry_memory_stream_fixture PUBLIC FILE_SET CXX_MODULES
    BASE_DIRS ../../tests/support FILES ../../tests/support/mock_byte_stream.cppm)
target_link_libraries(toneferry_memory_stream_fixture PUBLIC toneferry::core_audio)
toneferry_enable_warnings(toneferry_memory_stream_fixture)

add_library(toneferry_smoke_session STATIC smoke_session.cpp)
target_sources(toneferry_smoke_session PUBLIC FILE_SET CXX_MODULES FILES smoke_session.cppm)
target_link_libraries(toneferry_smoke_session PUBLIC toneferry::core_application PRIVATE toneferry_memory_stream_fixture)
toneferry_enable_warnings(toneferry_smoke_session)

add_executable(toneferry_core_test_host main.cpp)
target_link_libraries(toneferry_core_test_host PRIVATE toneferry_smoke_session)
toneferry_enable_warnings(toneferry_core_test_host)
