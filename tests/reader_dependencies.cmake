# Exercise the same guard used by configure and build, without modifying node_modules.
function(expect_reader_failure executable)
    execute_process(COMMAND "${CMAKE_COMMAND}" "-DBLUEPRINT_NODE_EXECUTABLE=${executable}"
        "-Dreader_dir=${CMAKE_CURRENT_BINARY_DIR}/missing-contracts" -P "${check}"
        RESULT_VARIABLE result ERROR_VARIABLE diagnostic)
    if(result EQUAL 0)
        message(FATAL_ERROR "Missing Reader dependencies were accepted")
    endif()
    foreach(expected IN ITEMS "npm --prefix tools/schema-contracts ci" "cmake --build" ${ARGN})
        if(NOT diagnostic MATCHES "${expected}")
            message(FATAL_ERROR "Missing guidance for ${expected}: ${diagnostic}")
        endif()
    endforeach()
endfunction()

expect_reader_failure("${CMAKE_CURRENT_BINARY_DIR}/missing-node" "Node.js executable not found")
expect_reader_failure("${node}" "typescript" "ajv" "@types/node")
