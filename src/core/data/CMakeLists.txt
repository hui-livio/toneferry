find_package(SQLite3 3.35 REQUIRED)

set(initial_migration "${CMAKE_CURRENT_SOURCE_DIR}/migrations/0001_initial.sql")
set_property(DIRECTORY APPEND PROPERTY CMAKE_CONFIGURE_DEPENDS "${initial_migration}")
file(READ "${initial_migration}" initial_sql)
file(SHA256 "${initial_migration}" initial_checksum)
configure_file(initial_migration.cppm.in initial_migration.cppm @ONLY)

add_library(toneferry_core_data STATIC database_service.cpp)
add_library(toneferry::core_data ALIAS toneferry_core_data)
target_sources(toneferry_core_data
    PUBLIC FILE_SET CXX_MODULES FILES data.cppm
    PRIVATE FILE_SET internal_modules TYPE CXX_MODULES BASE_DIRS "${CMAKE_CURRENT_BINARY_DIR}"
        FILES "${CMAKE_CURRENT_BINARY_DIR}/initial_migration.cppm")
target_link_libraries(toneferry_core_data PUBLIC toneferry::core_domain PRIVATE SQLite3::SQLite3)
toneferry_enable_warnings(toneferry_core_data)
