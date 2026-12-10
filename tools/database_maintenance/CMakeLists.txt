if(CMAKE_SYSTEM_NAME STREQUAL "Linux")
    add_executable(toneferry_database_maintenance main.cpp)
    set_target_properties(toneferry_database_maintenance PROPERTIES OUTPUT_NAME toneferry-db)
    target_link_libraries(toneferry_database_maintenance PRIVATE toneferry::core_data toneferry_arch_instance_lock)
    toneferry_enable_warnings(toneferry_database_maintenance)

    include(GNUInstallDirs)
    install(TARGETS toneferry_database_maintenance RUNTIME DESTINATION "${CMAKE_INSTALL_BINDIR}"
        COMPONENT ToneFerryDesktop)
endif()
