cmake_minimum_required(VERSION 3.22)

# Keep previous previews intact, including an editor that might still be running.
if(EXISTS "${destination}")
    string(TIMESTAMP stamp "%Y%m%d-%H%M%S")
    string(APPEND destination "-${stamp}")
endif()
if(EXISTS "${destination}")
    message(FATAL_ERROR "Preview directory already exists: ${destination}")
endif()

set(entry "tools/schema-contracts/blueprint-reader-cli.js")
foreach(input IN ITEMS "${editor}" "${node}" "${reader}/${entry}" "${deploy}")
    if(NOT EXISTS "${input}")
        message(FATAL_ERROR "Missing Windows preview dependency: ${input}")
    endif()
endforeach()

set(runtime "${destination}/v2-reader")
file(MAKE_DIRECTORY "${runtime}")
file(COPY_FILE "${editor}" "${destination}/BlueprintEditor.exe")
file(COPY "${reader}/" DESTINATION "${runtime}")
file(COPY_FILE "${node}" "${runtime}/node.exe")
execute_process(COMMAND "${deploy}" --no-translations --dir "${destination}"
                "${destination}/BlueprintEditor.exe" COMMAND_ERROR_IS_FATAL ANY)
if(NOT EXISTS "${destination}/platforms/qwindows.dll" AND
   NOT EXISTS "${destination}/platforms/qwindowsd.dll")
    message(FATAL_ERROR "Qt Windows platform plugin was not deployed")
endif()

# Exercise the staged reader with no project, provider, or developer checkout.
file(WRITE "${CMAKE_CURRENT_BINARY_DIR}/preview-catalog.json"
     [=[{"protocolVersion":2,"requestId":"smoke","operation":"catalog","registry":{"descriptors":[],"trustedLocks":[]}}]=])
execute_process(COMMAND "${runtime}/node.exe" "${runtime}/${entry}"
                WORKING_DIRECTORY "${destination}"
                INPUT_FILE "${CMAKE_CURRENT_BINARY_DIR}/preview-catalog.json"
                OUTPUT_VARIABLE reply TIMEOUT 15 COMMAND_ERROR_IS_FATAL ANY)
string(JSON status GET "${reply}" result status)
if(NOT status STREQUAL "catalog")
    message(FATAL_ERROR "Staged Blueprint Reader failed its catalog check")
endif()
message(STATUS "Windows preview ready: ${destination}/BlueprintEditor.exe")
