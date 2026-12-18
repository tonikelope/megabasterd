include(GNUInstallDirs)

set(notices_dir "${CMAKE_INSTALL_DATADIR}/licenses/megabasterd2")
install(FILES "${MB2_SDK_SOURCE}/LICENSE" DESTINATION "${notices_dir}" RENAME mega-sdk.txt)
if(MB2_BUILD_DESKTOP)
    install(FILES
        "${PROJECT_SOURCE_DIR}/src/ui/assets/OFL-AtkinsonHyperlegibleNext.txt"
        "${PROJECT_SOURCE_DIR}/src/ui/assets/OFL-NotoSansTamil.txt"
        "${PROJECT_SOURCE_DIR}/src/ui/assets/GPL-3.0-MegaBasterd-artwork.txt"
        "${PROJECT_SOURCE_DIR}/src/ui/assets/BSD-3-Clause-Qt-translations.txt"
        "${PROJECT_SOURCE_DIR}/src/ui/assets/LGPL-3.0-Qt.txt"
        "${PROJECT_SOURCE_DIR}/src/ui/assets/Qt-NOTICE.txt"
        "${PROJECT_SOURCE_DIR}/src/ui/assets/FFmpeg-NOTICE.txt"
        DESTINATION "${notices_dir}"
    )
endif()

set(runtime_ports glib libffi libgcrypt libgpg-error brotli bzip2 cryptopp curl dbus double-conversion freetype harfbuzz icu
                  libjpeg-turbo libpng libsecret libsodium libuv md4c openssl pcre2
                  qtbase qtdeclarative qtshadertools qtsvg sqlite3 zlib zstd)
foreach(port IN LISTS runtime_ports)
    set(notice "${VCPKG_INSTALLED_DIR}/${VCPKG_TARGET_TRIPLET}/share/${port}/copyright")
    if(EXISTS "${notice}")
        install(FILES "${notice}" DESTINATION "${notices_dir}" RENAME "${port}.txt")
    endif()
endforeach()

set(CPACK_PACKAGE_NAME "MegaBasterd2")
set(CPACK_PACKAGE_VERSION "${MB2_VERSION}")
set(CPACK_PACKAGE_VENDOR "MegaBasterd")
set(CPACK_PACKAGE_CHECKSUM SHA256)
if(WIN32)
    configure_file("${CMAKE_CURRENT_LIST_DIR}/InstallWindowsRuntime.cmake.in"
        "${CMAKE_CURRENT_BINARY_DIR}/InstallWindowsRuntime.cmake" @ONLY)
    install(SCRIPT "${CMAKE_CURRENT_BINARY_DIR}/InstallWindowsRuntime.cmake")
    set(CPACK_GENERATOR ZIP)
elseif(APPLE)
    set(CPACK_GENERATOR DragNDrop)
    set(CPACK_DMG_VOLUME_NAME "MegaBasterd2")
else()
    set(CPACK_GENERATOR TGZ)
endif()
include(CPack)
