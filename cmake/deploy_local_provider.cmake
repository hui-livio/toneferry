# Mirror the verified selector only. An archive update must not reuse bytes based on timestamps.
file(READ_SYMLINK "${stage}/distributed" version)
set(destination "${prefix}/share/toneferry/plugins/local-file")
file(MAKE_DIRECTORY "${destination}/${version}" "${prefix}/bin")
file(COPY_FILE "${stage}/${version}/local-provider.zip"
     "${destination}/${version}/local-provider.zip" ONLY_IF_DIFFERENT)
file(CREATE_LINK "${version}" "${destination}/distributed" SYMBOLIC)
file(CREATE_LINK "toneferry_desktop" "${prefix}/bin/toneferry" SYMBOLIC)
# Preserve existing build-tree launch commands. The real executable lives beside the Worker.
file(CREATE_LINK "bin/toneferry_desktop" "${prefix}/toneferry_desktop" SYMBOLIC)
file(COPY_FILE "${worker}" "${prefix}/bin/toneferry_quickjs_startup_worker" ONLY_IF_DIFFERENT)
