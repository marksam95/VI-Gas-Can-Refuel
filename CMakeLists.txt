cmake_minimum_required(VERSION 3.24)
project(ViseCppHookMod VERSION 1.0.0 LANGUAGES CXX)

set(GASCAN_DEBUG_DEPLOY_DIR "" CACHE PATH
    "Destination directory where GasCanRefuel.asi is copied after a Debug build")

set(VISE_SDK_INCLUDE_DIR "" CACHE PATH
    "Optional path to VISE sdk/include when building outside an installed VISE CMake package")

if(NOT TARGET vise::sdk_cpp)
    find_package(VISE 0.1 CONFIG QUIET)
endif()

if(NOT TARGET vise::sdk_cpp)
    if(VISE_SDK_INCLUDE_DIR STREQUAL "")
        get_filename_component(_repo_sdk_include "${CMAKE_CURRENT_SOURCE_DIR}/include" ABSOLUTE)
        if(EXISTS "${_repo_sdk_include}/vise.hpp" AND EXISTS "${_repo_sdk_include}/vise_game.hpp")
            set(VISE_SDK_INCLUDE_DIR "${_repo_sdk_include}")
        endif()
    endif()

    if(NOT EXISTS "${VISE_SDK_INCLUDE_DIR}/vise.hpp" OR NOT EXISTS "${VISE_SDK_INCLUDE_DIR}/vise_game.hpp")
        message(FATAL_ERROR
            "Could not locate VISE SDK headers (vise.hpp + vise_game.hpp). "
            "Pass -DCMAKE_PREFIX_PATH=<sdk-prefix> or -DVISE_SDK_INCLUDE_DIR=<path/to/sdk/include>.")
    endif()

    add_library(vise_hook_mod_sdk_local INTERFACE)
    target_include_directories(vise_hook_mod_sdk_local INTERFACE "${VISE_SDK_INCLUDE_DIR}")
    target_compile_features(vise_hook_mod_sdk_local INTERFACE cxx_std_20)
    add_library(vise::sdk_cpp ALIAS vise_hook_mod_sdk_local)
endif()

file(GLOB GASCAN_LANG_FILES CONFIGURE_DEPENDS "${CMAKE_CURRENT_SOURCE_DIR}/src/lang/*.ini")
set(GASCAN_GEN_DIR "${CMAKE_CURRENT_BINARY_DIR}/generated")
file(MAKE_DIRECTORY "${GASCAN_GEN_DIR}")
set(GASCAN_LOCALES_HEADER "${GASCAN_GEN_DIR}/embedded_locales.gen.hpp")

set(GASCAN_HEADER_CONTENT "#pragma once\n#include <array>\n\nnamespace gascan {\n\nstruct EmbeddedLocale {\n    const char* code;\n    const char* ini_content;\n};\n\ninline constexpr std::array<EmbeddedLocale, ")
list(LENGTH GASCAN_LANG_FILES GASCAN_LANG_COUNT)
string(APPEND GASCAN_HEADER_CONTENT "${GASCAN_LANG_COUNT}> kEmbeddedLocales{{\n")

foreach(LANG_FILE ${GASCAN_LANG_FILES})
    get_filename_component(LANG_CODE "${LANG_FILE}" NAME_WE)
    file(READ "${LANG_FILE}" LANG_TEXT)
    string(APPEND GASCAN_HEADER_CONTENT "    {\"${LANG_CODE}\", R\"GASCAN_INI(\n${LANG_TEXT}\n)GASCAN_INI\"},\n")
endforeach()

string(APPEND GASCAN_HEADER_CONTENT "}};\n\n} // namespace gascan\n")
file(WRITE "${GASCAN_LOCALES_HEADER}" "${GASCAN_HEADER_CONTENT}")

set(GASCAN_DEFAULT_STATIONS_INI "${CMAKE_CURRENT_SOURCE_DIR}/src/config/default_gas_stations.ini")
set_property(DIRECTORY APPEND PROPERTY CMAKE_CONFIGURE_DEPENDS "${GASCAN_DEFAULT_STATIONS_INI}")
set(GASCAN_STATIONS_HEADER "${GASCAN_GEN_DIR}/default_gas_stations.gen.hpp")

file(READ "${GASCAN_DEFAULT_STATIONS_INI}" GASCAN_STATIONS_TEXT)
file(WRITE "${GASCAN_STATIONS_HEADER}"
"#pragma once\n#include <string_view>\n\nnamespace gascan {\n\ninline constexpr std::string_view kDefaultGasStationsIni = R\"GASCAN_STATIONS(\n${GASCAN_STATIONS_TEXT}\n)GASCAN_STATIONS\";\n\n} // namespace gascan\n")


add_library(cpp_hook_mod MODULE
    "src/plugin.cpp"
    "src/gascan_inventory.cpp"
    "src/vehicle_fuel.cpp"
    "src/vehicle_refuel.cpp"
    "src/prompt_ui.cpp"
    "src/config/mod_config.cpp"
    "src/config/vise_menu.cpp"
    "src/lang/_localization.cpp"
    "src/pump_refuel.cpp"
)

target_include_directories(cpp_hook_mod PRIVATE "${GASCAN_GEN_DIR}")
target_include_directories(cpp_hook_mod PRIVATE "${CMAKE_CURRENT_SOURCE_DIR}/../VISE/core/include")
target_link_libraries(cpp_hook_mod PRIVATE vise::sdk_cpp)
target_compile_features(cpp_hook_mod PRIVATE cxx_std_20)

if(WIN32)
    set(_plugin_suffix ".asi")
else()
    set(_plugin_suffix ".so")
endif()

set_target_properties(cpp_hook_mod PROPERTIES
    CXX_EXTENSIONS OFF
    PREFIX ""
    OUTPUT_NAME "GasCanRefuel"
    SUFFIX "${_plugin_suffix}"
    LIBRARY_OUTPUT_DIRECTORY "${CMAKE_CURRENT_BINARY_DIR}/modules"
    RUNTIME_OUTPUT_DIRECTORY "${CMAKE_CURRENT_BINARY_DIR}/modules"
)


if(MSVC)
    target_compile_options(cpp_hook_mod PRIVATE /W4 /WX /permissive- /utf-8)
else()
    target_compile_options(cpp_hook_mod PRIVATE -Wall -Wextra -Wpedantic -Werror)
endif()


if(NOT GASCAN_DEBUG_DEPLOY_DIR STREQUAL "")
    add_custom_command(TARGET cpp_hook_mod POST_BUILD
        COMMAND $<$<CONFIG:Debug>:${CMAKE_COMMAND}>
        ARGS $<$<CONFIG:Debug>:-E> $<$<CONFIG:Debug>:copy_if_different>
             $<$<CONFIG:Debug>:$<TARGET_FILE:cpp_hook_mod>>
             $<$<CONFIG:Debug>:"${GASCAN_DEBUG_DEPLOY_DIR}/$<TARGET_FILE_NAME:cpp_hook_mod>">
        COMMENT "Deploying Debug GasCanRefuel.asi to ${GASCAN_DEBUG_DEPLOY_DIR}..."
    )
endif()

add_custom_command(TARGET cpp_hook_mod POST_BUILD
    COMMAND $<$<CONFIG:Release>:powershell.exe>
    ARGS $<$<CONFIG:Release>:-NoProfile>
         $<$<CONFIG:Release>:-ExecutionPolicy> $<$<CONFIG:Release>:Bypass>
         $<$<CONFIG:Release>:-File> $<$<CONFIG:Release>:"${CMAKE_CURRENT_SOURCE_DIR}/scripts/package_release.ps1">
         $<$<CONFIG:Release>:-TargetFile> $<$<CONFIG:Release>:"$<TARGET_FILE:cpp_hook_mod>">
    COMMENT "Packaging Release ZIP (VI_GasCanRefuel_v...)..."
)

