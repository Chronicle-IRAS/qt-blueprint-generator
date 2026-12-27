cmake_minimum_required(VERSION 3.22)

# Run in a separate cmake -P process so the developer's environment is untouched.
if(NOT WIN32 OR "$ENV{SystemRoot}" STREQUAL "")
    message(FATAL_ERROR "Run this preview check on Windows")
endif()
if(NOT DEFINED preview OR preview STREQUAL "")
    message(FATAL_ERROR "Set -Dpreview=<extracted Windows preview directory>")
endif()
get_filename_component(preview "${preview}" ABSOLUTE)
foreach(item IN ITEMS "BlueprintEditor.exe" "qt.conf" "START-HERE.md"
                      "v2-reader/node.exe" "v2-reader/tools/schema-contracts/blueprint-reader-cli.js")
    if(NOT EXISTS "${preview}/${item}")
        message(FATAL_ERROR "Incomplete Windows preview. Extract the entire ZIP. Missing ${item}")
    endif()
endforeach()
if(NOT EXISTS "${preview}/platforms/qwindows.dll" AND
   NOT EXISTS "${preview}/platforms/qwindowsd.dll")
    message(FATAL_ERROR "Qt Windows platform plugin was not deployed. Check windeployqt.")
endif()

if(NOT EXISTS "${preview}/tls/qschannelbackend.dll" AND
   NOT EXISTS "${preview}/tls/qschannelbackendd.dll")
    message(FATAL_ERROR "Qt Schannel TLS plugin was not deployed. Check windeployqt.")
endif()

# Load the real Windows platform plugin, never a developer's Qt or Node runtime.
set(ENV{PATH} "$ENV{SystemRoot}\\System32;$ENV{SystemRoot}")
foreach(key IN ITEMS QT_PLUGIN_PATH QT_QPA_PLATFORM_PLUGIN_PATH QT_QPA_PLATFORMTHEME
                     QT_STYLE_OVERRIDE QML_IMPORT_PATH QML2_IMPORT_PATH QT_LOGGING_RULES
                     QT_DEBUG_PLUGINS QT_FATAL_WARNINGS NODE_OPTIONS NODE_PATH BLUEPRINT_AI_API_KEY)
    unset(ENV{${key}})
endforeach()
set(ENV{QT_QPA_PLATFORM} "windows")
execute_process(COMMAND "${preview}/BlueprintEditor.exe" --check-windows-preview
                WORKING_DIRECTORY "${preview}" TIMEOUT 30
                RESULT_VARIABLE result OUTPUT_QUIET ERROR_QUIET)
if(NOT result STREQUAL "0")
    message(FATAL_ERROR "Isolated preview check failed (${result}). See START-HERE.md for repair steps.")
endif()
message(STATUS "Windows preview passed with only system PATH: Qt window, Schannel TLS and Reader catalog")
