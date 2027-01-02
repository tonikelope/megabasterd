find_package(Qt6 6.5 REQUIRED COMPONENTS Gui LinguistTools Network Qml Quick QuickControls2 Widgets)

find_package(OpenSSL REQUIRED COMPONENTS Crypto)
find_package(CURL REQUIRED)
find_package(ZLIB REQUIRED)
function(mb2_crypter_library target)
    add_library(${target} STATIC ../mega/megacrypter.cpp ../mega/mc_checkpoint.cpp ../mega/sdk_checkpoint.cpp)
    target_link_libraries(${target} PUBLIC mb2_mega PRIVATE MEGA::SDKlib Qt6::Core CURL::libcurl OpenSSL::Crypto)
    target_compile_definitions(${target} PRIVATE QT_NO_KEYWORDS)
    if(MB2_ENABLE_SDK_ROUTE_PROVIDER)
        target_compile_definitions(${target} PRIVATE MB2_SDK_ROUTE_PROVIDER=1)
    endif()
    mb2_application_target(${target})
endfunction()
mb2_crypter_library(mb2_megacrypter)

# Every built-in catalog has the same keys (verified by desktop.catalogs).
find_package(Python3 REQUIRED COMPONENTS Interpreter)
set(translation_keys "${CMAKE_CURRENT_BINARY_DIR}/translation_keys.inc")
add_custom_command(OUTPUT "${translation_keys}"
    COMMAND Python3::Interpreter -I -B "${PROJECT_SOURCE_DIR}/scripts/translation_keys.py"
            "${CMAKE_CURRENT_SOURCE_DIR}/i18n/megabasterd2_es.ts" "${translation_keys}"
    DEPENDS "${PROJECT_SOURCE_DIR}/scripts/translation_keys.py" i18n/megabasterd2_es.ts
    VERBATIM)
set(desktop_controllers
    "${translation_keys}"
    misc_network.hpp misc_network.cpp
    account_web.cpp account_web.hpp profile_reset.hpp
    automation.cpp automation.hpp
    desktop_instance.cpp
    desktop_instance.hpp
    account_controller.cpp
    account_controller.hpp
    video_metadata.hpp
    video_metadata.cpp
    upload_previews.cpp
    upload_previews.hpp
    upload_journal.cpp
    upload_journal.hpp
    upload_imports.cpp
    upload_imports.hpp
    upload_review.cpp
    upload_review.hpp
    upload_queue.cpp
    upload_allocation.cpp
    upload_cleanup.cpp upload_cleanup.hpp
    upload_queue.hpp
    sealed_file.cpp
    sealed_file.hpp
    profile_archive.cpp
    profile_archive.hpp
    account_backup.cpp
    account_backup.hpp
    doctor_store.cpp
    doctor_store.hpp
    doctor_import.cpp
    doctor_import.hpp
    account_cache.cpp
    account_cache.hpp
    account_links.cpp
    account_links.hpp
    account_checks.cpp
    account_checks.hpp
    account_book.cpp
    account_book.hpp
    mail_inbox.cpp
    mail_inbox.hpp
    mail_provider.hpp
    account_email.hpp
    file_tools.hpp
    native_file_copy.hpp
    file_revision.cpp file_revision.hpp
    file_tools.cpp
    dlc_importer.cpp dlc_importer.hpp
    download_links.cpp
    diagnostic_log.cpp
    diagnostic_log.hpp
    desktop_preferences.cpp
    desktop_preferences.hpp
    link_clipboard.hpp
    link_clipboard.cpp
    proxy_sources.cpp
    proxy_sources.hpp
    proxy_test_file.cpp
    proxy_test_file.hpp
    proxy_test_trace.hpp
    proxy_controller.cpp
    proxy_controller.hpp
    folder_cache.cpp
    folder_cache.hpp
    watch_folder.cpp
    watch_folder.hpp
    public_folder_controller.cpp
    public_folder_controller.hpp
    transfer_controller.cpp
    transfer_controller.hpp
    transfer_meter.hpp
)
if(WIN32)
    include(../../cmake/WebView.cmake)
    list(APPEND desktop_controllers account_web_windows.cpp)
else()
    list(APPEND desktop_controllers account_web_unix.cpp)
endif()

qt_add_executable(megabasterd2 streaming.cpp streaming.hpp main.cpp release_update.hpp release_update.cpp desktop_tray.cpp desktop_tray.hpp ${desktop_controllers})
target_include_directories(megabasterd2 PRIVATE "${CMAKE_CURRENT_BINARY_DIR}")
set_target_properties(megabasterd2 PROPERTIES
    AUTOMOC ON
    WIN32_EXECUTABLE ON
    MACOSX_BUNDLE ON
    MACOSX_BUNDLE_GUI_IDENTIFIER io.github.tonikelope.megabasterd2
    MACOSX_BUNDLE_BUNDLE_NAME "MegaBasterd2"
    MACOSX_BUNDLE_BUNDLE_VERSION "${PROJECT_VERSION}"
    MACOSX_BUNDLE_SHORT_VERSION_STRING "${PROJECT_VERSION}"
)
mb2_application_target(megabasterd2)
target_compile_definitions(megabasterd2 PRIVATE MB2_APPLICATION_VERSION="${MB2_VERSION}")
target_link_libraries(megabasterd2 PRIVATE CURL::libcurl ZLIB::ZLIB mb2_account unofficial::sqlite3::sqlite3 unofficial-sodium::sodium mb2_credentials mb2_megacrypter OpenSSL::Crypto mb2_mega mb2_persistence mb2_smartproxy Qt6::Gui Qt6::Network Qt6::Qml Qt6::Quick Qt6::QuickControls2 Qt6::Widgets)

if(WIN32)
    target_link_libraries(megabasterd2 PRIVATE mb2_webview gdi32 user32 comctl32)
    enable_language(RC)
    configure_file(assets/app-icon.rc.in app-icon.rc @ONLY)
    set_source_files_properties("${CMAKE_CURRENT_BINARY_DIR}/app-icon.rc" PROPERTIES
        OBJECT_DEPENDS "${CMAKE_CURRENT_SOURCE_DIR}/assets/app-spade.ico")
    target_sources(megabasterd2 PRIVATE "${CMAKE_CURRENT_BINARY_DIR}/app-icon.rc")
endif()

qt_add_qml_module(megabasterd2
    URI MegaBasterd.Desktop
    VERSION 1.0
    RESOURCE_PREFIX /qt/qml
    QML_FILES
        AboutDialog.qml
        AutomationPage.qml
        AccountPage.qml
        UploadOptions.qml
        DestinationAccess.qml
        VideoBadges.qml
        VideoDetails.qml
        ActionChoice.qml
        AppMenuItem.qml
        ActionMenu.qml
        LinkConfirmation.qml
        AccountLinksDialog.qml
        AccountChecksDialog.qml
        MailInboxDialog.qml
        AccountList.qml
        DoctorTree.qml
        AccountAddressesDialog.qml
        DoctorNodeDialog.qml
        SavedFilesDialog.qml
        ImportAccountsDialog.qml
        AccountBackupDialog.qml
        AppButton.qml
        AppIcon.qml
        SectionTitle.qml
        AppCheckBox.qml
        AppSwitch.qml
        AppComboBox.qml
        DialogMoveArea.qml
        AppTextField.qml
        AppTextArea.qml
        AppTextScroll.qml
        AppTheme.qml
        EditMenu.qml
        FileToolsPage.qml
        FileActionArt.qml
        Main.qml
        ProxyPage.qml
        DiagnosticPage.qml
        DialogParagraph.qml
        DownloadOptions.qml
        SelectionTree.qml
        PublicFolderPage.qml
        TransferBadge.qml
        SettingStepper.qml
        SizeTag.qml
        CompletionTag.qml
        TransferTitle.qml
        UploadAddress.qml
        TransferList.qml
        QueueView.qml
        SearchEyes.qml
        ReorderList.qml
        ReorderRow.qml
    RESOURCES
        assets/AtkinsonHyperlegibleNext.ttf
        assets/CoronaPokerSans-Tamil.ttf
        assets/app-spade.png
        assets/app-spade.ico
        assets/megadoctor-frame.png
        assets/brand.png
        assets/about/dot_com2.png
        assets/about/m_in_spain.png
        assets/about/mbasterd_logo_nuevo.png
        assets/about/mega_crypter.png
)

# MSVC 14.51 warns about unreachable Qt metatype branches in generated QML.
# Keep /WX and all diagnostics for the hand-written application sources.
if(MSVC)
    set_property(SOURCE "${CMAKE_CURRENT_BINARY_DIR}/.rcc/qmlcache/megabasterd2_QueueView_qml.cpp"
                      "${CMAKE_CURRENT_BINARY_DIR}/.rcc/qmlcache/megabasterd2_PublicFolderPage_qml.cpp"
                      "${CMAKE_CURRENT_BINARY_DIR}/.rcc/qmlcache/megabasterd2_AccountPage_qml.cpp"
                      "${CMAKE_CURRENT_BINARY_DIR}/.rcc/qmlcache/megabasterd2_AutomationPage_qml.cpp"
                      "${CMAKE_CURRENT_BINARY_DIR}/.rcc/qmlcache/megabasterd2_UploadOptions_qml.cpp"
                      "${CMAKE_CURRENT_BINARY_DIR}/.rcc/qmlcache/megabasterd2_DestinationAccess_qml.cpp"
                      "${CMAKE_CURRENT_BINARY_DIR}/.rcc/qmlcache/megabasterd2_AccountList_qml.cpp"
                      "${CMAKE_CURRENT_BINARY_DIR}/.rcc/qmlcache/megabasterd2_AppIcon_qml.cpp"
                      "${CMAKE_CURRENT_BINARY_DIR}/.rcc/qmlcache/megabasterd2_FileActionArt_qml.cpp"
                      "${CMAKE_CURRENT_BINARY_DIR}/.rcc/qmlcache/megabasterd2_TransferBadge_qml.cpp"
                      "${CMAKE_CURRENT_BINARY_DIR}/.rcc/qmlcache/megabasterd2_TransferTitle_qml.cpp"
                      "${CMAKE_CURRENT_BINARY_DIR}/.rcc/qmlcache/megabasterd2_DiagnosticPage_qml.cpp"
                      "${CMAKE_CURRENT_BINARY_DIR}/.rcc/qmlcache/megabasterd2_Main_qml.cpp"
                      "${CMAKE_CURRENT_BINARY_DIR}/.rcc/qmlcache/megabasterd2_ProxyPage_qml.cpp"
        APPEND PROPERTY COMPILE_OPTIONS /wd4702)
endif()

set(desktop_translation_options)
set(qt_translations_dir "${QT6_INSTALL_PREFIX}/${QT6_INSTALL_TRANSLATIONS}")
if(Qt6_VERSION VERSION_GREATER_EQUAL 6.9
        AND EXISTS "${qt_translations_dir}/qtbase_es.qm"
        AND EXISTS "${qt_translations_dir}/qtdeclarative_es.qm")
    list(APPEND desktop_translation_options MERGE_QT_TRANSLATIONS QT_TRANSLATION_CATALOGS qtbase qtdeclarative)
endif()
# Compile the reviewed catalogs without registering an in-place lupdate target.
# A fresh reference is always generated separately from the checked-in files.
qt_add_lrelease(megabasterd2
    TS_FILES
        i18n/megabasterd2_af_ZA.ts
        i18n/megabasterd2_bg_BG.ts
        i18n/megabasterd2_ca_ES.ts
        i18n/megabasterd2_cs_CZ.ts
        i18n/megabasterd2_da_DK.ts
        i18n/megabasterd2_de_DE.ts
        i18n/megabasterd2_el_GR.ts
        i18n/megabasterd2_es.ts
        i18n/megabasterd2_fi_FI.ts
        i18n/megabasterd2_fr_FR.ts
        i18n/megabasterd2_gd_GB.ts
        i18n/megabasterd2_gl_ES.ts
        i18n/megabasterd2_hu_HU.ts
        i18n/megabasterd2_it_IT.ts
        i18n/megabasterd2_ja_JP.ts
        i18n/megabasterd2_lt_LT.ts
        i18n/megabasterd2_nb_NO.ts
        i18n/megabasterd2_nl_NL.ts
        i18n/megabasterd2_pl_PL.ts
        i18n/megabasterd2_pt_BR.ts
        i18n/megabasterd2_pt_PT.ts
        i18n/megabasterd2_ru_RU.ts
        i18n/megabasterd2_sk_SK.ts
        i18n/megabasterd2_sv_SE.ts
        i18n/megabasterd2_ta_IN.ts
        i18n/megabasterd2_tr_TR.ts
        i18n/megabasterd2_uk_UA.ts
        i18n/megabasterd2_vi_VN.ts
        i18n/megabasterd2_zh_CN.ts
        i18n/megabasterd2_zh_TW.ts
    QM_FILES_OUTPUT_VARIABLE desktop_catalogs
    OPTIONS -nounfinished
    ${desktop_translation_options}
)
qt_add_resources(megabasterd2 megabasterd2_translations
    PREFIX "/i18n" BASE "${CMAKE_CURRENT_BINARY_DIR}" FILES ${desktop_catalogs})
add_custom_target(update_translations
    COMMAND Python3::Interpreter -B "${PROJECT_SOURCE_DIR}/tests/desktop/catalogs.py"
            --lupdate "$<TARGET_FILE:Qt6::lupdate>"
    COMMENT "Compare the reviewed catalogs with the application sources (read-only)"
    VERBATIM)

include(GNUInstallDirs)
# Use the same native FFmpeg build as MegaDoctor, isolated from the SDK and Qt.
if(WIN32 OR APPLE OR CMAKE_SYSTEM_NAME STREQUAL "Linux")
    find_package(Python3 REQUIRED COMPONENTS Interpreter)
    string(TOLOWER "${CMAKE_SYSTEM_NAME}" video_system)
    if(APPLE)
        set(video_system macosx)
        set(video_cpu "${CMAKE_SYSTEM_PROCESSOR}")
        if(CMAKE_OSX_ARCHITECTURES)
            set(video_cpu "${CMAKE_OSX_ARCHITECTURES}")
        endif()
        if(NOT video_cpu MATCHES "^(arm64|x86_64)$")
            message(FATAL_ERROR "Build one macOS architecture per bundle")
        endif()
    elseif(CMAKE_SYSTEM_NAME STREQUAL "Linux" AND CMAKE_SYSTEM_PROCESSOR MATCHES "^(aarch64|arm64)$")
        set(video_cpu arm64)
    elseif(CMAKE_SYSTEM_PROCESSOR MATCHES "^(AMD64|amd64|x86_64|X86_64)$")
        set(video_cpu x86_64)
    else()
        message(FATAL_ERROR "Unsupported desktop media runtime architecture")
    endif()
    set(video_dir "${CMAKE_CURRENT_BINARY_DIR}/media")
    if(CMAKE_CONFIGURATION_TYPES)
        set(video_dir "${CMAKE_CURRENT_BINARY_DIR}/$<CONFIG>/media")
    endif()
    add_custom_target(mb2_video_tools
        COMMAND Python3::Interpreter -I -B "${PROJECT_SOURCE_DIR}/scripts/prepare_video.py"
                "${video_system}-${video_cpu}" "${CMAKE_BINARY_DIR}/media-cache" "${video_dir}"
        VERBATIM)
    add_dependencies(megabasterd2 mb2_video_tools)
    if(APPLE)
        add_custom_command(TARGET megabasterd2 POST_BUILD
            COMMAND "${CMAKE_COMMAND}" -E copy_directory "${video_dir}" "$<TARGET_BUNDLE_CONTENT_DIR:megabasterd2>/Resources/media"
            VERBATIM)
    else()
        install(DIRECTORY "${video_dir}" DESTINATION "${CMAKE_INSTALL_BINDIR}" USE_SOURCE_PERMISSIONS)
    endif()
endif()
install(TARGETS megabasterd2
    BUNDLE DESTINATION .
    RUNTIME DESTINATION ${CMAKE_INSTALL_BINDIR}
)
if(WIN32 AND VCPKG_APPLOCAL_DEPS)
    # Keep the application-local DLLs resolved from the vcpkg SDK dependencies.
    install(CODE "
        file(GLOB runtime_dlls \"$<TARGET_FILE_DIR:megabasterd2>/*.dll\")
        if(runtime_dlls)
            file(INSTALL DESTINATION \"\${CMAKE_INSTALL_PREFIX}/${CMAKE_INSTALL_BINDIR}\" TYPE FILE FILES \${runtime_dlls})
        endif()
    ")
endif()
set(runtime_options)
if(CMAKE_SYSTEM_NAME STREQUAL "Linux")
    set_target_properties(megabasterd2 PROPERTIES INSTALL_RPATH "$ORIGIN/../${CMAKE_INSTALL_LIBDIR}")
    if(Qt6_VERSION VERSION_GREATER_EQUAL 6.10)
        # Qt normally picks only the host's default display backend.
        list(APPEND runtime_options
            INCLUDE_PLUGINS qxcb qwayland qoffscreen
            INCLUDE_PLUGIN_TYPES wayland-decoration-client wayland-shell-integration wayland-graphics-integration-client
            EXCLUDE_PLUGIN_TYPES generic qmltooling egldeviceintegrations)
    endif()
endif()
if(MSVC AND CMAKE_SIZEOF_VOID_P EQUAL 8 AND DEFINED ENV{VCToolsRedistDir}
   AND CMAKE_SYSTEM_PROCESSOR MATCHES "^(AMD64|amd64|x86_64)$" AND Qt6_VERSION VERSION_GREATER_EQUAL 6.7)
    file(TO_CMAKE_PATH "$ENV{VCToolsRedistDir}" redist_root)
    file(GLOB desktop_crt "${redist_root}/x64/Microsoft.VC*.CRT/*.dll")
    if(desktop_crt)
        install(FILES ${desktop_crt} DESTINATION ${CMAKE_INSTALL_BINDIR} CONFIGURATIONS Release RelWithDebInfo MinSizeRel)
        list(APPEND runtime_options NO_COMPILER_RUNTIME)
    endif()
endif()
qt_generate_deploy_qml_app_script(
    ${runtime_options}
    TARGET megabasterd2
    OUTPUT_SCRIPT deployment_script
    NO_TRANSLATIONS
    NO_UNSUPPORTED_PLATFORM_ERROR
)
install(SCRIPT "${deployment_script}")

if(BUILD_TESTING)
    add_executable(mb2_release_test misc_network.cpp ../../tests/release_update_test.cpp release_update.hpp release_update.cpp)
    mb2_application_target(mb2_release_test)
    set_target_properties(mb2_release_test PROPERTIES AUTOMOC ON)
    target_include_directories(mb2_release_test PRIVATE "${CMAKE_CURRENT_SOURCE_DIR}")
    target_link_libraries(mb2_release_test PRIVATE Qt6::Gui Qt6::Network mb2_account CURL::libcurl)
    add_test(NAME desktop.release COMMAND mb2_release_test)
    set(crypter_test_library mb2_megacrypter)
    if(MB2_TEST_MEGACRYPTER)
        set(crypter_test_library mb2_crypter_loopback)
        mb2_crypter_library(mb2_crypter_loopback)
        target_compile_definitions(mb2_crypter_loopback PRIVATE MB2_MC_LOOPBACK_FIXTURE)
    endif()
    qt_add_executable(mb2_desktop_smoke streaming.cpp streaming.hpp desktop_smoke.cpp ../../tests/desktop/tray.cpp desktop_tray.cpp desktop_tray.hpp ${desktop_controllers})
    target_include_directories(mb2_desktop_smoke PRIVATE "${CMAKE_CURRENT_BINARY_DIR}")
    target_compile_definitions(mb2_desktop_smoke PRIVATE MB2_DESKTOP_TEST=1)
    set_target_properties(mb2_desktop_smoke PROPERTIES AUTOMOC ON MACOSX_BUNDLE OFF)
    mb2_application_target(mb2_desktop_smoke)
    target_compile_definitions(mb2_desktop_smoke PRIVATE MB2_APPLICATION_VERSION="${MB2_VERSION}")
    target_link_libraries(mb2_desktop_smoke PRIVATE CURL::libcurl ZLIB::ZLIB mb2_account MEGA::SDKlib unofficial::sqlite3::sqlite3 unofficial-sodium::sodium mb2_credentials ${crypter_test_library} OpenSSL::Crypto mb2_mega mb2_persistence mb2_smartproxy Qt6::Gui Qt6::Network Qt6::Qml Qt6::Quick Qt6::QuickControls2 Qt6::Widgets)
    if(WIN32)
        target_link_libraries(mb2_desktop_smoke PRIVATE mb2_webview user32 comctl32)
    endif()
    add_dependencies(mb2_desktop_smoke megabasterd2)
    add_test(NAME desktop.dlc COMMAND mb2_desktop_smoke --dlc)
    add_test(NAME desktop.smoke COMMAND mb2_desktop_smoke "${CMAKE_CURRENT_SOURCE_DIR}/Main.qml")
    add_test(NAME desktop.i18n.es COMMAND mb2_desktop_smoke "${CMAKE_CURRENT_SOURCE_DIR}/Main.qml"
        --spanish "${CMAKE_CURRENT_BINARY_DIR}/megabasterd2_es.qm")
    add_test(NAME desktop.split.stress COMMAND mb2_desktop_smoke --stress-cuts)
    set(desktop_tests desktop.dlc desktop.smoke desktop.i18n.es desktop.split.stress)
    find_package(Python3 QUIET COMPONENTS Interpreter)
    if(Python3_Interpreter_FOUND)
        find_program(MB2_TEST_OPENSSL openssl HINTS "C:/Program Files/Git/usr/bin")
        if(MB2_TEST_OPENSSL)
            add_test(NAME desktop.proxy_list COMMAND Python3::Interpreter -B
                "${CMAKE_CURRENT_SOURCE_DIR}/../../tests/desktop/proxy_list.py"
                "$<TARGET_FILE:mb2_desktop_smoke>" "${MB2_TEST_OPENSSL}")
            add_test(NAME desktop.general_proxy COMMAND Python3::Interpreter -B
                "${CMAKE_CURRENT_SOURCE_DIR}/../../tests/desktop/general_proxy.py"
                "$<TARGET_FILE:mb2_desktop_smoke>" "${MB2_TEST_OPENSSL}")
            list(APPEND desktop_tests desktop.proxy_list desktop.general_proxy)
        endif()
        add_test(NAME desktop.translation_profile COMMAND Python3::Interpreter -B
                 "${CMAKE_CURRENT_SOURCE_DIR}/../../tests/desktop/translation_profile.py"
                 "$<TARGET_FILE:mb2_desktop_smoke>" "$<TARGET_FILE:Qt6::lrelease>")
        list(APPEND desktop_tests desktop.translation_profile)
        add_test(NAME desktop.catalogs COMMAND Python3::Interpreter -B
                 "${CMAKE_CURRENT_SOURCE_DIR}/../../tests/desktop/catalogs.py" --lupdate "$<TARGET_FILE:Qt6::lupdate>")
    endif()
    if(MB2_TEST_NATIVE_CREDENTIAL_VAULT)
        add_test(NAME desktop.automation COMMAND mb2_desktop_smoke --automation)
        list(APPEND desktop_tests desktop.automation)
        add_test(NAME desktop.queue.native COMMAND mb2_desktop_smoke "${CMAKE_CURRENT_SOURCE_DIR}/Main.qml" --native-queue)
        set_tests_properties(desktop.queue.native PROPERTIES SKIP_RETURN_CODE 77)
        list(APPEND desktop_tests desktop.queue.native)
    endif()
    if(MB2_TEST_MEGACRYPTER)
        find_package(Python3 REQUIRED COMPONENTS Interpreter)
        add_test(NAME desktop.streaming COMMAND Python3::Interpreter
            "${CMAKE_CURRENT_SOURCE_DIR}/../../tests/mega/megacrypter_fixture.py" --stream $<TARGET_FILE:mb2_desktop_smoke>)
        list(APPEND desktop_tests desktop.streaming)
        add_test(NAME desktop.download.waits COMMAND Python3::Interpreter
            "${CMAKE_CURRENT_SOURCE_DIR}/../../tests/mega/megacrypter_fixture.py" --queue $<TARGET_FILE:mb2_desktop_smoke>)
        list(APPEND desktop_tests desktop.download.waits)
    endif()
    set(test_locale "en_US.UTF-8")
    if(CMAKE_SYSTEM_NAME STREQUAL "Linux")
        set(test_locale "C.UTF-8")
    endif()
    set_tests_properties(${desktop_tests} PROPERTIES
        ENVIRONMENT "QT_QPA_PLATFORM=offscreen;QT_QUICK_BACKEND=software;LANG=${test_locale};LC_ALL=${test_locale}"
        TIMEOUT 120)
    # This scenario also waits for real pointer, keyboard tooltip and animation
    # delays. A Release run already takes 58 s on Windows. Leave room for
    # software rendering on slower hosts without extending individual waits.
    set_tests_properties(desktop.i18n.es PROPERTIES TIMEOUT 360)
    set_property(TEST desktop.smoke APPEND PROPERTY ENVIRONMENT "MB2_ROW_TRANSLATION=${CMAKE_CURRENT_BINARY_DIR}/megabasterd2_es.qm")
    add_test(NAME desktop.profile_backup COMMAND mb2_desktop_smoke --profile-backup
        "${CMAKE_CURRENT_SOURCE_DIR}/../../tests/desktop/backups")
    set_tests_properties(desktop.profile_backup PROPERTIES
        ENVIRONMENT "QT_QPA_PLATFORM=offscreen;QT_QUICK_BACKEND=software" TIMEOUT 135)
    add_test(NAME desktop.tray COMMAND mb2_desktop_smoke --tray "${CMAKE_CURRENT_SOURCE_DIR}/assets/app-spade.ico")
    set_tests_properties(desktop.tray PROPERTIES TIMEOUT 60)
    if(WIN32)
        set_tests_properties(desktop.tray PROPERTIES ENVIRONMENT "QT_QPA_PLATFORM=windows")
    else()
        set_tests_properties(desktop.tray PROPERTIES ENVIRONMENT "QT_QPA_PLATFORM=offscreen")
    endif()
    list(APPEND desktop_tests desktop.tray desktop.profile_backup)
    if(TARGET Qt6::QOffscreenIntegrationPlugin)
        set_property(TEST ${desktop_tests} APPEND PROPERTY ENVIRONMENT
            "QT_QPA_PLATFORM_PLUGIN_PATH=$<TARGET_FILE_DIR:Qt6::QOffscreenIntegrationPlugin>")
    endif()
    if(TARGET Qt6::QJpegPlugin)
        set_property(TEST ${desktop_tests} APPEND PROPERTY ENVIRONMENT
            "QT_PLUGIN_PATH=$<TARGET_FILE_DIR:Qt6::QJpegPlugin>/..")
    endif()
    if(WIN32)
        set_property(TEST ${desktop_tests} APPEND PROPERTY ENVIRONMENT
            "QT_FORCE_STDERR_LOGGING=1")
        if(QT6_INSTALL_PREFIX AND QT6_INSTALL_QML)
            cmake_path(ABSOLUTE_PATH QT6_INSTALL_QML BASE_DIRECTORY "${QT6_INSTALL_PREFIX}"
                NORMALIZE OUTPUT_VARIABLE desktop_qml_imports)
            set_property(TEST ${desktop_tests} APPEND PROPERTY ENVIRONMENT
                "QML_IMPORT_PATH=${desktop_qml_imports}")
        endif()
        set_property(TEST ${desktop_tests} APPEND PROPERTY ENVIRONMENT_MODIFICATION
            "PATH=path_list_prepend:$<TARGET_FILE_DIR:Qt6::Core>")
    endif()
endif()

option(MB2_TEST_MEGACRYPTER "Run the local MegaCrypter fixture with Python and PyCryptodome" OFF)
if(BUILD_TESTING AND MB2_TEST_MEGACRYPTER)
    find_package(Python3 REQUIRED COMPONENTS Interpreter)
    add_executable(mb2_mc_smoke ../../tests/mega/megacrypter_smoke.cpp)
    target_compile_definitions(mb2_mc_smoke PRIVATE QT_NO_KEYWORDS MB2_MC_LOOPBACK_FIXTURE)
    target_link_libraries(mb2_mc_smoke PRIVATE mb2_crypter_loopback MEGA::SDKlib Qt6::Core CURL::libcurl OpenSSL::Crypto)
    if(MB2_ENABLE_SDK_ROUTE_PROVIDER)
        target_compile_definitions(mb2_mc_smoke PRIVATE MB2_SDK_ROUTE_PROVIDER=1)
    endif()
    mb2_application_target(mb2_mc_smoke)
    add_test(NAME megacrypter.protocol COMMAND Python3::Interpreter
        "${CMAKE_CURRENT_SOURCE_DIR}/../../tests/mega/megacrypter_fixture.py" $<TARGET_FILE:mb2_mc_smoke>)
    set_tests_properties(megacrypter.protocol PROPERTIES TIMEOUT 225)
    if(WIN32)
        set_property(TEST megacrypter.protocol APPEND PROPERTY ENVIRONMENT_MODIFICATION
            "PATH=path_list_prepend:$<TARGET_FILE_DIR:Qt6::Core>")
    endif()
endif()

mb2_apply_test_policy()
