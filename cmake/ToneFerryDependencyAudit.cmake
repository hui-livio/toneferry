function(toneferry_export_dependency_metadata)
    # Codemodel 2.9 distinguishes effective link edges from build ordering and
    # identifies directory-local imported targets. Only the audit needs 4.2.
    if(CMAKE_VERSION VERSION_LESS 4.2)
        message(FATAL_ERROR "The Core dependency audit requires CMake 4.2 or later (codemodel 2.9).")
    endif()
    cmake_file_api(QUERY API_VERSION 1 CODEMODEL 2.9)

    # The expanded trace records this ID only for the configure that generates it.
    # Refresh it even when the File API reply is unchanged.
    string(RANDOM LENGTH 32 ALPHABET 0123456789abcdef audit_id)
    file(GENERATE OUTPUT "${CMAKE_BINARY_DIR}/core-audit-configure-id" CONTENT "${audit_id}\n")

    # Static and interface libraries have no final link command of their own.
    # Generate a consumer for each root so CMake selects the actual imported
    # artifacts and expands inherited link options, without building a probe.
    set(source "${CMAKE_CURRENT_BINARY_DIR}/core-link-consumer.cpp")
    file(GENERATE OUTPUT "${source}" CONTENT "int main() { return 0; }\n")
    foreach(root IN ITEMS toneferry_core_domain toneferry_core_audio toneferry_core_plugin
                          toneferry_core_application toneferry_core_test_host)
        if(NOT TARGET "${root}")
            message(FATAL_ERROR "Missing required Core dependency audit target: ${root}")
        endif()
        get_target_property(type "${root}" TYPE)
        if(NOT type STREQUAL "EXECUTABLE")
            add_executable("audit_consumer_${root}" EXCLUDE_FROM_ALL "${source}")
            target_link_libraries("audit_consumer_${root}" PRIVATE "${root}")
        endif()
    endforeach()
endfunction()
