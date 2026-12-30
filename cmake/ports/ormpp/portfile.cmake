vcpkg_from_github(
    OUT_SOURCE_PATH source
    REPO qicosmos/ormpp
    REF 3db4ad34e0d42ac4da3a6e43e31484f0b810d11e
    SHA512 e913c6186b2ecdf23c068c8d2af05f4c03dfc649e90eef853ae68325c724b5498c67cf2a2a24e2f70b8c728c0019b6f31d4d45acacefaf6ad42e0e8da22bc3c9
)
file(INSTALL "${source}/ormpp" DESTINATION "${CURRENT_PACKAGES_DIR}/include")
vcpkg_install_copyright(FILE_LIST "${source}/LICENSE")
