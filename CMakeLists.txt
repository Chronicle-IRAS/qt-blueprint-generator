cmake_minimum_required(VERSION 3.22)

project(BlueprintEditor LANGUAGES CXX)

find_program(BLUEPRINT_NODE_EXECUTABLE NAMES node)
set(BLUEPRINT_READER_DEPENDENCIES_AVAILABLE TRUE)
foreach(reader_dependency IN ITEMS typescript ajv fast-deep-equal fast-uri json-schema-traverse require-from-string)
    if(NOT EXISTS "${PROJECT_SOURCE_DIR}/tools/schema-contracts/node_modules/${reader_dependency}/package.json")
        set(BLUEPRINT_READER_DEPENDENCIES_AVAILABLE FALSE)
    endif()
endforeach()
if(BLUEPRINT_NODE_EXECUTABLE AND BLUEPRINT_READER_DEPENDENCIES_AVAILABLE)
    add_custom_target(blueprint_v2_reader ALL
        COMMAND "${BLUEPRINT_NODE_EXECUTABLE}" "${PROJECT_SOURCE_DIR}/tools/schema-contracts/build-reader.mjs" "${PROJECT_BINARY_DIR}/v2-reader"
        WORKING_DIRECTORY "${PROJECT_SOURCE_DIR}/tools/schema-contracts" VERBATIM)
endif()

option(BUILD_MANUAL_AI_INTEGRATION
    "Build the opt-in real-provider manual integration executable"
    OFF)

set(CMAKE_CXX_STANDARD 17)
set(CMAKE_CXX_STANDARD_REQUIRED ON)
set(CMAKE_CXX_EXTENSIONS OFF)

find_package(Qt6 REQUIRED COMPONENTS LinguistTools Network Widgets)

qt_standard_project_setup()

qt_add_library(BlueprintEditorCore STATIC
    src/ui/theme.cpp
    src/ui/theme.h
    src/ai/ai_connection_tester.cpp
    src/ai/ai_connection_tester.h
    src/ai/ai_client.h
    src/ai/ai_provider_settings.cpp
    src/ai/ai_provider_settings.h
    src/ai/fake_ai_client.cpp
    src/ai/fake_ai_client.h
    src/ai/openai_compatible_client.cpp
    src/ai/openai_compatible_client.h
    src/app/ai_settings_dialog.cpp
    src/app/ai_settings_dialog.h
    src/app/candidate_review_dialog.cpp
    src/app/candidate_review_dialog.h
    src/app/review_diff_model.cpp
    src/app/review_diff_model.h
    src/app/review_diff_widget.cpp
    src/app/review_diff_widget.h
    src/app/generation_controller.cpp
    src/app/generation_controller.h
    src/app/validation_diagnostics_dialog.cpp
    src/app/validation_diagnostics_dialog.h
    src/app/main_window.cpp
    src/app/main_window.h
    src/app/blueprint_v2_history.h
    src/app/blueprint_v2_reader.cpp
    src/app/blueprint_v2_reader.h
    src/app/blueprint_v2_project_dialog.cpp
    src/app/blueprint_v2_project_dialog.h
    src/app/blueprint_v2_view.cpp
    src/app/blueprint_v2_view.h
    src/app/blueprint_v2_canvas_helpers.h
    src/app/blueprint_v2_layout.cpp
    src/app/blueprint_v2_layout.h
    src/app/blueprint_v2_edit_dialog.cpp
    src/app/blueprint_v2_edit_dialog.h
    src/app/editor_example.cpp
    src/app/editor_example.h
    src/app/workspace_browser_widget.cpp
    src/app/workspace_browser_widget.h
    src/workspace/workspace_file_policy.cpp
    src/workspace/workspace_file_policy.h
    src/blueprint/blueprint_document.cpp
    src/blueprint/blueprint_document.h
    src/blueprint/blueprint_serializer.cpp
    src/blueprint/blueprint_serializer.h
    src/blueprint/blueprint_validator.cpp
    src/blueprint/blueprint_validator.h
    src/generation/ir_compiler.cpp
    src/generation/ir_compiler.h
    src/generation/generation_service.cpp
    src/generation/generation_service.h
    src/generation/prompt_compiler.cpp
    src/generation/prompt_compiler.h
    src/generation/project_scaffolder.cpp
    src/generation/project_scaffolder.h
    src/generation/review_feedback_formatter.cpp
    src/generation/review_feedback_formatter.h
    src/generation/runtime_assembler.cpp
    src/generation/runtime_assembler.h
    src/generation/blueprint_v2_runtime.cpp
    src/generation/blueprint_v2_runtime.h
    src/generation/workspace_io.cpp
    src/generation/workspace_io.h
    src/generation/candidate_store.cpp
    src/generation/review_store.cpp
    src/workspace/external_code_importer.cpp
    src/workspace/external_code_importer.h
    src/workspace/build_service.cpp
    src/workspace/build_service.h
    src/workspace/project_exporter.cpp
    src/workspace/project_exporter.h
    src/workspace/project_exporter_recovery_p.h
)

set(editor_example_root "${PROJECT_SOURCE_DIR}/tests/fixtures/p2b-qt-generation")
set(editor_example_candidates
    "${editor_example_root}/candidates/compute.cpp"
    "${editor_example_root}/candidates/result.cpp"
)
# The implementations are reviewable source text, never editor translation units.
set_source_files_properties(${editor_example_candidates} PROPERTIES HEADER_FILE_ONLY TRUE SKIP_AUTOGEN TRUE)
qt_add_resources(BlueprintEditorCore "offline_editor_example"
    PREFIX "/editor-example"
    BASE "${editor_example_root}"
    FILES
        "${editor_example_root}/blueprint.json"
        "${editor_example_root}/trust.json"
        ${editor_example_candidates}
)

target_include_directories(BlueprintEditorCore PUBLIC
    ${PROJECT_SOURCE_DIR}/src
)

target_link_libraries(BlueprintEditorCore PUBLIC
    Qt6::Widgets
    PRIVATE
    Qt6::Network
)

qt_add_executable(BlueprintEditor
    src/main.cpp
)
qt_add_resources(BlueprintEditor "editor_icons"
    PREFIX "/"
    FILES resources/BlueprintEditor.png
)
if(WIN32)
    enable_language(RC)
    target_sources(BlueprintEditor PRIVATE resources/BlueprintEditor.rc)
endif()

target_link_libraries(BlueprintEditor PRIVATE
    BlueprintEditorCore
)
if(TARGET blueprint_v2_reader)
    add_dependencies(BlueprintEditor blueprint_v2_reader)
endif()

if(BUILD_MANUAL_AI_INTEGRATION)
    qt_add_executable(manual_ai_integration
        tools/manual_ai_integration.cpp
        tools/manual_ai_integration_support.cpp
        tools/manual_ai_integration_support.h
    )
    target_include_directories(manual_ai_integration PRIVATE ${PROJECT_SOURCE_DIR})
    target_link_libraries(manual_ai_integration PRIVATE BlueprintEditorCore Qt6::Network)
endif()

include(CTest)

if(BUILD_TESTING)
    find_package(Qt6 REQUIRED COMPONENTS Test)
    add_subdirectory(tests)
endif()

set(translation_targets BlueprintEditor)
if(BUILD_TESTING)
    list(APPEND translation_targets tst_language_switch tst_theme_switch tst_ai_settings_dialog tst_generation_workflow tst_candidate_review_dialog tst_p2c_review_ui tst_editor_theme tst_validation_diagnostics_dialog tst_blueprint_persistence tst_workspace_browser tst_workspace_main_integration tst_blueprint_v2_gui)
endif()

qt_add_translations(
    TARGETS ${translation_targets}
    SOURCE_TARGETS BlueprintEditorCore
    TS_FILES translations/BlueprintEditor_zh_CN.ts
    RESOURCE_PREFIX "/i18n"
)
