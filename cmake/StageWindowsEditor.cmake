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
set(license "${CMAKE_CURRENT_LIST_DIR}/../LICENSE")
foreach(input IN ITEMS "${editor}" "${node}" "${reader_build}" "${guide}" "${license}" "${deploy}")
    if(NOT EXISTS "${input}")
        message(FATAL_ERROR "Missing Windows preview dependency: ${input}")
    endif()
endforeach()

if(DEFINED BLUEPRINT_WINDOWS_NOTICES_FILE)
    if("${BLUEPRINT_WINDOWS_NOTICES_FILE}" STREQUAL "" OR NOT EXISTS "${BLUEPRINT_WINDOWS_NOTICES_FILE}"
       OR IS_DIRECTORY "${BLUEPRINT_WINDOWS_NOTICES_FILE}")
        message(FATAL_ERROR "BLUEPRINT_WINDOWS_NOTICES_FILE must name an existing text file: ${BLUEPRINT_WINDOWS_NOTICES_FILE}")
    endif()
    file(SIZE "${BLUEPRINT_WINDOWS_NOTICES_FILE}" notices_size)
    if(notices_size EQUAL 0)
        message(FATAL_ERROR "BLUEPRINT_WINDOWS_NOTICES_FILE is empty: ${BLUEPRINT_WINDOWS_NOTICES_FILE}")
    endif()
endif()

# Rebuild into a fresh directory. A developer's v2-reader output can contain
# stale scripts or unrelated files and must never be copied wholesale.
set(runtime "${destination}/v2-reader")
file(MAKE_DIRECTORY "${runtime}")
execute_process(COMMAND "${node}" "${reader_build}" "${runtime}"
                COMMAND_ERROR_IS_FATAL ANY)
file(COPY_FILE "${editor}" "${destination}/BlueprintEditor.exe")
file(COPY_FILE "${node}" "${runtime}/node.exe")
file(COPY_FILE "${guide}" "${destination}/START-HERE.md")
file(COPY_FILE "${license}" "${destination}/LICENSE")
if(DEFINED BLUEPRINT_WINDOWS_NOTICES_FILE)
    file(COPY_FILE "${BLUEPRINT_WINDOWS_NOTICES_FILE}" "${destination}/THIRD-PARTY-NOTICES.txt")
endif()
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
