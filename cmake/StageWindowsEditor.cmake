cmake_minimum_required(VERSION 3.22)

# Keep previous folders and ZIPs intact, even if only one of the pair remains.
if(EXISTS "${destination}" OR EXISTS "${destination}.zip")
    string(TIMESTAMP stamp "%Y%m%d-%H%M%S")
    string(APPEND destination "-${stamp}")
endif()
if(EXISTS "${destination}" OR EXISTS "${destination}.zip")
    message(FATAL_ERROR "Preview destination already exists: ${destination}")
endif()

set(reader_build "${CMAKE_CURRENT_LIST_DIR}/../tools/schema-contracts/build-reader.mjs")
set(guide "${CMAKE_CURRENT_LIST_DIR}/../doc/windows-preview.md")
foreach(input IN ITEMS "${editor}" "${node}" "${reader_build}" "${guide}" "${deploy}")
    if(NOT EXISTS "${input}")
        message(FATAL_ERROR "Missing Windows preview dependency: ${input}")
    endif()
endforeach()

# Rebuild into a fresh directory. A developer's v2-reader output can contain
# stale scripts or unrelated files and must never be copied wholesale.
set(runtime "${destination}/v2-reader")
file(MAKE_DIRECTORY "${runtime}")
execute_process(COMMAND "${node}" "${reader_build}" "${runtime}"
                COMMAND_ERROR_IS_FATAL ANY)
file(COPY_FILE "${editor}" "${destination}/BlueprintEditor.exe")
file(COPY_FILE "${node}" "${runtime}/node.exe")
file(COPY_FILE "${guide}" "${destination}/START-HERE.md")
execute_process(COMMAND "${deploy}" --no-translations --dir "${destination}"
                "${destination}/BlueprintEditor.exe" COMMAND_ERROR_IS_FATAL ANY)
file(WRITE "${destination}/qt.conf" "[Paths]\nPrefix=.\nPlugins=.\n")
execute_process(COMMAND "${CMAKE_COMMAND}" "-Dpreview=${destination}"
                -P "${CMAKE_CURRENT_LIST_DIR}/CheckWindowsEditor.cmake"
                COMMAND_ERROR_IS_FATAL ANY)

# Store a single relative root folder so extraction cannot scatter files.
get_filename_component(parent "${destination}" DIRECTORY)
get_filename_component(folder "${destination}" NAME)
execute_process(COMMAND "${CMAKE_COMMAND}" -E tar cf "${destination}.zip" --format=zip "${folder}"
                WORKING_DIRECTORY "${parent}" COMMAND_ERROR_IS_FATAL ANY)
file(SHA256 "${destination}.zip" digest)
message(STATUS "Windows preview ready: ${destination}/BlueprintEditor.exe")
message(STATUS "Windows ZIP: ${destination}.zip")
message(STATUS "SHA256: ${digest}")
