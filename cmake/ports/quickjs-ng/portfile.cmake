vcpkg_from_github(
    OUT_SOURCE_PATH source
    REPO quickjs-ng/quickjs
    REF v${VERSION}
    SHA512 8ed91ecca1a509dd67bdb57ca3fda237b1502710043dbbea1335a95e054e4bf1ef0c4c4eba7869d59e2b2bbf6faf2a1c1394a05f231ee78f6d981e9c5460cef0
)
vcpkg_check_linkage(ONLY_STATIC_LIBRARY)
vcpkg_cmake_configure(SOURCE_PATH "${source}" OPTIONS -DQJS_BUILD_LIBC=OFF)
vcpkg_cmake_install()
vcpkg_cmake_config_fixup(PACKAGE_NAME qjs CONFIG_PATH lib/cmake/qjs)
vcpkg_copy_tools(TOOL_NAMES qjs qjsc AUTO_CLEAN)
file(REMOVE_RECURSE "${CURRENT_PACKAGES_DIR}/debug/include" "${CURRENT_PACKAGES_DIR}/debug/share")
vcpkg_install_copyright(FILE_LIST "${source}/LICENSE" "${source}/libunicode-table.h")
