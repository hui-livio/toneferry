find_package(Catch2 3 CONFIG QUIET)
if(NOT Catch2_FOUND OR NOT TARGET Catch2::Catch2WithMain)
    message(FATAL_ERROR
        "ToneFerry tests require Catch2 v3. Install the system catch2 package, "
        "provide Catch2_DIR, or configure with -DTONEFERRY_BUILD_TESTS=OFF.")
endif()
include(Catch)

if(CMAKE_CXX_COMPILER_ID STREQUAL "Clang" AND CMAKE_CXX_COMPILER_VERSION VERSION_GREATER_EQUAL 22
   AND CMAKE_CXX_COMPILER_VERSION VERSION_LESS 23)
    # Catch2 3.7 expands __COUNTER__ under Clang 22's C2y extension warning.
    add_compile_definitions(CATCH_CONFIG_NO_COUNTER)
endif()

add_subdirectory(support)

add_executable(toneferry_tests)
target_compile_definitions(toneferry_tests PRIVATE TONE_FERRY_TEST_EXPECTED_VERSION="${PROJECT_VERSION}")
target_link_libraries(toneferry_tests PRIVATE toneferry_test_support toneferry::core_application toneferry::ui_presentation
    Threads::Threads Catch2::Catch2WithMain)
toneferry_enable_warnings(toneferry_tests)

add_subdirectory(unit)
add_subdirectory(component)
add_subdirectory(e2e)

add_test(NAME toneferry.core.host COMMAND toneferry_core_test_host)
find_package(Python3 QUIET COMPONENTS Interpreter)
if(Python3_Interpreter_FOUND)
    add_test(NAME toneferry.architecture.module_layout COMMAND "${Python3_EXECUTABLE}"
             "${CMAKE_CURRENT_SOURCE_DIR}/architecture/test_module_layout.py")
    add_test(NAME toneferry.architecture.playback_comments COMMAND "${Python3_EXECUTABLE}"
             "${CMAKE_CURRENT_SOURCE_DIR}/architecture/test_playback_comments.py")
    add_test(NAME toneferry.DB-06.storage_schema COMMAND "${Python3_EXECUTABLE}"
             "${CMAKE_CURRENT_SOURCE_DIR}/architecture/test_plugin_storage_schema.py")
    add_test(NAME toneferry.DB-15.schema COMMAND "${Python3_EXECUTABLE}"
             "${CMAKE_CURRENT_SOURCE_DIR}/architecture/test_queue_resume_schema.py")
endif()
catch_discover_tests(toneferry_tests TEST_SPEC "~[offline-acceptance]" TEST_PREFIX "toneferry."
                    DISCOVERY_MODE PRE_TEST)
