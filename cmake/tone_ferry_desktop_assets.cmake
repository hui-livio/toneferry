if(NOT TARGET toneferry_desktop OR NOT TARGET toneferry_desktop_local_playback)
    return()
endif()

include(GNUInstallDirs)
block()
    include("${CMAKE_CURRENT_LIST_DIR}/tone_ferry_identity.cmake")
    set(TONEFERRY_RELEASE_VCPKG_PREFIX "${TONEFERRY_VCPKG_PREFIX}" CACHE INTERNAL "Header prefix for release checks")
    set(icons "${CMAKE_INSTALL_DATADIR}/icons/hicolor")
    set(licenses "${CMAKE_INSTALL_DATADIR}/licenses/toneferry")
    set(assets "${PROJECT_SOURCE_DIR}/assets")

    install(FILES "${assets}/branding/toneferry-icon.svg"
        DESTINATION "${icons}/scalable/apps" RENAME "${TONEFERRY_APPLICATION_ID}.svg" COMPONENT ToneFerryDesktop)
    foreach(size IN ITEMS 16 32 48 64 128 256)
        install(FILES "${assets}/branding/icon-sizes/toneferry-${size}.png"
            DESTINATION "${icons}/${size}x${size}/apps" RENAME "${TONEFERRY_APPLICATION_ID}.png" COMPONENT ToneFerryDesktop)
    endforeach()
    install(FILES "${PROJECT_SOURCE_DIR}/LICENSE" "${assets}/release_assets.json"
        DESTINATION "${licenses}" COMPONENT ToneFerryDesktop)
    install(FILES "${assets}/NOTICE"
        DESTINATION "${licenses}" COMPONENT ToneFerryDesktop)
    foreach(header IN ITEMS ormpp frozen)
        install(FILES "${TONEFERRY_VCPKG_PREFIX}/share/${header}/copyright" RENAME LICENSE
            DESTINATION "${licenses}/${header}" COMPONENT ToneFerryDesktop)
    endforeach()

    # The local codec build installs its notices alongside the exact static libraries it compiled.
    set(codec_notices "${TONEFERRY_FFMPEG_libavformat_PREFIX}/share/licenses/ffmpeg")
    if(TONEFERRY_FFMPEG_libavformat_PREFIX AND EXISTS "${codec_notices}/local-build.txt")
        install(FILES "${codec_notices}/COPYING.LGPLv2.1" "${codec_notices}/LICENSE.md"
            "${codec_notices}/local-build.txt" DESTINATION "${licenses}/ffmpeg" COMPONENT ToneFerryDesktop)
    endif()

    # The selected Iguana headers may come from a different installation than the bundled copy.
    set(TONEFERRY_IGUANA_LICENSE "" CACHE FILEPATH "License for the selected Iguana headers")
    set(TONEFERRY_FLUENT_LICENSE_DIR "" CACHE PATH "Fluent-Qt SDK notices")

    if(NOT TONEFERRY_IGUANA_LICENSE)
        set(TONEFERRY_IGUANA_LICENSE "${TONEFERRY_VCPKG_PREFIX}/share/iguana/copyright")
    endif()
    if(NOT TONEFERRY_FLUENT_LICENSE_DIR)
        get_filename_component(sdk_prefix "${FluentQt_DIR}/../../.." ABSOLUTE)
        set(TONEFERRY_FLUENT_LICENSE_DIR "${sdk_prefix}/share/licenses/FluentQt")
    endif()

    # Development SDKs may omit distribution files. Release staging is checked by check_release_assets.py.
    if(EXISTS "${TONEFERRY_IGUANA_LICENSE}" AND NOT IS_DIRECTORY "${TONEFERRY_IGUANA_LICENSE}")
        install(FILES "${TONEFERRY_IGUANA_LICENSE}" DESTINATION "${licenses}/iguana"
            RENAME LICENSE COMPONENT ToneFerryDesktop)
    else()
        message(WARNING "Missing Iguana license. Set TONEFERRY_IGUANA_LICENSE before distribution.")
    endif()
    foreach(notice IN ITEMS LICENSE THIRD_PARTY_NOTICES.md TRADEMARKS.md third_party/inter/LICENSE.txt
            third_party/fluentui-system-icons/LICENSE.txt third_party/fluentui-system-icons/NOTICE.txt)
        set(source "${TONEFERRY_FLUENT_LICENSE_DIR}/${notice}")
        if(EXISTS "${source}" AND NOT IS_DIRECTORY "${source}")
            cmake_path(GET notice PARENT_PATH folder)
            install(FILES "${source}" DESTINATION "${licenses}/FluentQt/${folder}" COMPONENT ToneFerryDesktop)
        else()
            message(WARNING "Missing ${source}. Set TONEFERRY_FLUENT_LICENSE_DIR before distribution.")
        endif()
    endforeach()
endblock()
