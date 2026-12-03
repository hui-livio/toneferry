set(sample_file "${CMAKE_CURRENT_SOURCE_DIR}/sample.flac")
# Link the resource object directly so its registration is not discarded as an unused archive member.
add_library(toneferry_sample_resource OBJECT)
target_link_libraries(toneferry_sample_resource PRIVATE Qt6::Core)
qt_add_resources(toneferry_sample_resource toneferry_sample_asset
    PREFIX "/toneferry" BASE "${CMAKE_CURRENT_SOURCE_DIR}" FILES "${sample_file}")
set(toneferry_sample_asset "${sample_file}" PARENT_SCOPE)
