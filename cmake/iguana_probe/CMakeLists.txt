cmake_minimum_required(VERSION 4.5)
project(IguanaProbe LANGUAGES CXX)

set(plugin "${CMAKE_CURRENT_SOURCE_DIR}/../../src/core/plugin")
add_library(reader STATIC "${plugin}/src/manifest_json_reader.cpp")
target_sources(reader PRIVATE FILE_SET CXX_MODULES BASE_DIRS "${plugin}/detail"
    FILES "${plugin}/detail/manifest_json_reader.cppm")
target_include_directories(reader SYSTEM PRIVATE "${IGUANA_INCLUDE}")
set_target_properties(reader PROPERTIES CXX_STANDARD 23 CXX_STANDARD_REQUIRED ON CXX_EXTENSIONS OFF)
