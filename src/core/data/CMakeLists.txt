toneferry_require_package(SQLite3 sqlite 3.35)
if(NOT EXISTS "${PROJECT_SOURCE_DIR}/third_party/ormpp/ormpp/query.hpp")
    message(FATAL_ERROR "Prepare the pinned query headers with git submodule update --init third_party/ormpp\n"
        "Or install all Arch build dependencies: ./scripts/install_arch_deps.sh")
endif()

set(initial_migration "${CMAKE_CURRENT_SOURCE_DIR}/migrations/0001_initial.sql")
set_property(DIRECTORY APPEND PROPERTY CMAKE_CONFIGURE_DEPENDS "${initial_migration}")
file(READ "${initial_migration}" initial_sql)
file(SHA256 "${initial_migration}" initial_checksum)
configure_file(initial_migration.cppm.in initial_migration.cppm @ONLY)

add_library(toneferry_core_data STATIC database_local_search.cpp database_service.cpp database_preferences.cpp database_queue.cpp database_provider_storage.cpp)
add_library(toneferry::core_data ALIAS toneferry_core_data)
target_sources(toneferry_core_data
    PUBLIC FILE_SET CXX_MODULES FILES data_module.cppm data.cppm
    PRIVATE FILE_SET internal_modules TYPE CXX_MODULES BASE_DIRS "${CMAKE_CURRENT_BINARY_DIR}" "${CMAKE_CURRENT_SOURCE_DIR}"
        FILES "${CMAKE_CURRENT_BINARY_DIR}/initial_migration.cppm" settings_rows.cppm plugin_storage_rows.cppm
            local_queue_rows.cppm local_asset_rows.cppm local_library_rows.cppm database_connection.cppm database_repository.cppm)
target_include_directories(toneferry_core_data SYSTEM PRIVATE "${PROJECT_SOURCE_DIR}/third_party/ormpp")
target_link_libraries(toneferry_core_data PUBLIC toneferry::core_domain PRIVATE SQLite3::SQLite3)
toneferry_enable_warnings(toneferry_core_data)
