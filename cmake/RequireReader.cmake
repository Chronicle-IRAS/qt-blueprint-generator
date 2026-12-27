# Used during both configuration and the reader build.
function(reader_error reason)
    message(FATAL_ERROR
        "Blueprint Reader unavailable: ${reason}\n"
        "Install Node.js >=24.18.1 <25 (npm 11.16+), put node on PATH, then from the repository root run:\n"
        "  npm --prefix tools/schema-contracts ci --include=dev\n"
        "  cmake -S . -B build -U BLUEPRINT_NODE_EXECUTABLE\n"
        "  cmake --build build --target BlueprintEditor\n"
        "For the library alone use -DBUILD_BLUEPRINT_EDITOR=OFF -DBUILD_TESTING=OFF.")
endfunction()

if(NOT BLUEPRINT_NODE_EXECUTABLE OR NOT EXISTS "${BLUEPRINT_NODE_EXECUTABLE}")
    reader_error("Node.js executable not found")
endif()
execute_process(COMMAND "${BLUEPRINT_NODE_EXECUTABLE}" -p "process.versions.node"
    OUTPUT_VARIABLE node_version OUTPUT_STRIP_TRAILING_WHITESPACE
    RESULT_VARIABLE node_result TIMEOUT 10)
if(NOT node_result STREQUAL "0" OR node_version VERSION_LESS 24.18.1 OR NOT node_version VERSION_LESS 25)
    reader_error("unsupported or unusable Node.js (${node_version})")
endif()

set(missing "")
foreach(dep IN ITEMS typescript @types/node ajv fast-deep-equal fast-uri json-schema-traverse require-from-string undici-types)
    if(NOT EXISTS "${reader_dir}/node_modules/${dep}/package.json")
        list(APPEND missing "${dep}")
    endif()
endforeach()
foreach(entry IN ITEMS typescript/bin/tsc @types/node/index.d.ts ajv/dist/ajv.js)
    if(NOT EXISTS "${reader_dir}/node_modules/${entry}")
        list(APPEND missing "${entry}")
    endif()
endforeach()
if(missing)
    list(JOIN missing ", " detail)
    reader_error("missing dependencies: ${detail}")
endif()
