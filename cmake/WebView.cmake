# Pin the official Microsoft SDK. Only the static loader is linked.
set(webview_version "1.0.3800.47")
set(webview_hash "10048ce88c166b7f29a563fcdb9487d71bac5723777cd0a98b5c5a0e71cff344551a0bc27410b0cb0f8482a9ecdec7454a45ad0d2a7ae998fc347ead15598889")
set(webview_dir "${CMAKE_BINARY_DIR}/webview2-${webview_version}")
set(webview_file "${webview_dir}/sdk.zip")
file(MAKE_DIRECTORY "${webview_dir}")
file(DOWNLOAD
    "https://api.nuget.org/v3-flatcontainer/microsoft.web.webview2/${webview_version}/microsoft.web.webview2.${webview_version}.nupkg"
    "${webview_file}" EXPECTED_HASH "SHA512=${webview_hash}" TLS_VERIFY ON TIMEOUT 90)
if(NOT EXISTS "${webview_dir}/LICENSE.txt")
    file(ARCHIVE_EXTRACT INPUT "${webview_file}" DESTINATION "${webview_dir}"
        PATTERNS "build/native/include/WebView2.h" "build/native/x64/WebView2LoaderStatic.lib" "LICENSE.txt")
endif()
add_library(mb2_webview INTERFACE)
target_include_directories(mb2_webview SYSTEM INTERFACE "${webview_dir}/build/native/include")
target_link_libraries(mb2_webview INTERFACE "${webview_dir}/build/native/x64/WebView2LoaderStatic.lib" version shlwapi ole32)
install(FILES "${webview_dir}/LICENSE.txt" DESTINATION share/licenses/megabasterd2 RENAME WebView2.txt)
