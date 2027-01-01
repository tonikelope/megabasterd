cmake_minimum_required(VERSION 3.25)

if(NOT MB2_DEPENDENCIES_DIR)
    message(FATAL_ERROR "Set MB2_DEPENDENCIES_DIR to a directory for the two dependency checkouts")
endif()

include("${CMAKE_CURRENT_LIST_DIR}/DependencyRevisions.cmake")
find_package(Git REQUIRED)

function(fetch_revision directory url revision)
    file(MAKE_DIRECTORY "${directory}")
    if(NOT EXISTS "${directory}/.git")
        execute_process(COMMAND "${GIT_EXECUTABLE}" init --quiet "${directory}"
                        COMMAND_ERROR_IS_FATAL ANY)
    endif()
    execute_process(COMMAND "${GIT_EXECUTABLE}" -C "${directory}" rev-parse --verify HEAD
                    RESULT_VARIABLE result OUTPUT_VARIABLE head OUTPUT_STRIP_TRAILING_WHITESPACE
                    ERROR_QUIET)
    if(result EQUAL 0)
        if(NOT head STREQUAL revision)
            message(FATAL_ERROR "${directory} is at ${head}. Use a fresh directory for ${revision}.")
        endif()
        return()
    endif()
    if(CMAKE_HOST_WIN32)
        execute_process(COMMAND "${GIT_EXECUTABLE}" -C "${directory}" config core.longpaths true
                        COMMAND_ERROR_IS_FATAL ANY)
    endif()
    execute_process(COMMAND "${GIT_EXECUTABLE}" -C "${directory}" fetch --no-tags --depth=1 "${url}" "${revision}"
                    COMMAND_ERROR_IS_FATAL ANY)
    execute_process(COMMAND "${GIT_EXECUTABLE}" -C "${directory}" switch --detach "${revision}"
                    COMMAND_ERROR_IS_FATAL ANY)
endfunction()

# Keep older patched checkouts intact when the pinned SDK changes.
string(SUBSTRING "${MB2_MEGA_SDK_REVISION}" 0 12 sdk_id)
set(sdk_name "sdk-${sdk_id}")
fetch_revision("${MB2_DEPENDENCIES_DIR}/${sdk_name}" "https://github.com/meganz/sdk.git" "${MB2_MEGA_SDK_REVISION}")
# Upgrade only recognized revisions in development caches. A fresh SDK
# receives the complete patches in the Windows or Linux build script.
foreach(change IN ITEMS 0002-socks4 0002-proxy-timeout 0007-slot-occupancy 0007-passive-meter)
    set(upgrade "${CMAKE_CURRENT_LIST_DIR}/../third_party/mega-sdk/upgrades/${change}.patch")
    execute_process(COMMAND "${GIT_EXECUTABLE}" -C "${MB2_DEPENDENCIES_DIR}/${sdk_name}" apply --check "${upgrade}"
                    RESULT_VARIABLE applicable ERROR_QUIET)
    if(applicable EQUAL 0)
        execute_process(COMMAND "${GIT_EXECUTABLE}" -C "${MB2_DEPENDENCIES_DIR}/${sdk_name}" apply "${upgrade}"
                        COMMAND_ERROR_IS_FATAL ANY)
    endif()
endforeach()

fetch_revision("${MB2_DEPENDENCIES_DIR}/vcpkg" "https://github.com/microsoft/vcpkg.git" "${MB2_VCPKG_REVISION}")
file(WRITE "${MB2_DEPENDENCIES_DIR}/sdk-directory.txt" "${sdk_name}\n")
