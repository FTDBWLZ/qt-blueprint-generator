cmake_minimum_required(VERSION 3.22)

project(BlueprintEditor LANGUAGES CXX)

option(BUILD_BLUEPRINT_EDITOR "Build the desktop editor (requires the Blueprint Reader)" ON)
include(CTest)

if(BUILD_BLUEPRINT_EDITOR OR BUILD_TESTING)
    find_program(BLUEPRINT_NODE_EXECUTABLE NAMES node)
    set(reader_dir "${PROJECT_SOURCE_DIR}/tools/schema-contracts")
    set(reader_check "${PROJECT_SOURCE_DIR}/cmake/RequireReader.cmake")
    include("${reader_check}")
    set(reader_output "${PROJECT_BINARY_DIR}/v2-reader")
    if(BUILD_BLUEPRINT_EDITOR)
        # The editor resolves the Reader relative to the executable, including multi-config builds.
        set(reader_output "$<TARGET_FILE_DIR:BlueprintEditor>/v2-reader")
    endif()
    # Recheck at build time in case node_modules changed after configuration.
    add_custom_target(blueprint_v2_reader ALL
        COMMAND "${CMAKE_COMMAND}" "-DBLUEPRINT_NODE_EXECUTABLE=${BLUEPRINT_NODE_EXECUTABLE}"
                "-Dreader_dir=${reader_dir}" -P "${reader_check}"
        COMMAND "${BLUEPRINT_NODE_EXECUTABLE}" "${reader_dir}/build-reader.mjs" "${reader_output}"
        WORKING_DIRECTORY "${reader_dir}" VERBATIM)
endif()

option(BUILD_MANUAL_AI_INTEGRATION
    "Build the opt-in real-provider manual integration executable"
    OFF)

set(CMAKE_CXX_STANDARD 17)
set(CMAKE_CXX_STANDARD_REQUIRED ON)
set(CMAKE_CXX_EXTENSIONS OFF)

find_package(Qt6 REQUIRED COMPONENTS Network Widgets)
if(BUILD_BLUEPRINT_EDITOR OR BUILD_TESTING)
    find_package(Qt6 REQUIRED COMPONENTS LinguistTools)
endif()

qt_standard_project_setup()

qt_add_library(BlueprintEditorCore STATIC
    src/ui/theme.cpp
    src/ui/theme.h
    src/ai/ai_connection_tester.cpp
    src/ai/ai_connection_tester.h
    src/ai/ai_client.h
    src/ai/ai_credential_store.cpp
    src/ai/ai_credential_store.h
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
    src/app/project_paths.cpp
    src/app/project_paths.h
    src/app/project_history.h
    src/app/project_history_dialog.h
    src/app/project_history_dialog.cpp
    src/app/project_history.cpp
    src/app/project_snapshot.cpp
    src/app/project_snapshot_p.h
    src/app/blueprint_v2_history.h
    src/app/blueprint_v2_reader.cpp
    src/app/blueprint_v2_reader.h
    src/app/blueprint_v2_project_dialog.cpp
    src/app/blueprint_v2_project_dialog.h
    src/app/blueprint_v2_view.cpp
    src/app/blueprint_v2_view.h
    src/app/blueprint_v2_router.cpp
    src/app/blueprint_v2_router.h
    src/app/blueprint_welcome_panel.cpp
    src/app/blueprint_welcome_panel.h
    src/app/blueprint_v2_canvas_helpers.h
    src/app/blueprint_v2_layout.cpp
    src/app/blueprint_v2_layout.h
    src/app/blueprint_v2_edit_dialog.cpp
    src/app/blueprint_v2_edit_dialog.h
    src/app/plain_line_breaks.h
    src/app/editor_example.cpp
    src/app/editor_example.h
    src/app/generation_plan_dialog.cpp
    src/app/generation_plan_dialog.h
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
    src/workspace/runtime_launcher.cpp
    src/workspace/runtime_launcher.h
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

qt_add_resources(BlueprintEditorCore "qt_editor_catalog"
    PREFIX "/qt-editor-catalog"
    BASE "${PROJECT_SOURCE_DIR}/examples/blueprint-v2-editor"
    FILES "${PROJECT_SOURCE_DIR}/examples/blueprint-v2-editor/trust.json"
)

target_include_directories(BlueprintEditorCore PUBLIC
    ${PROJECT_SOURCE_DIR}/src
)

target_link_libraries(BlueprintEditorCore PUBLIC
    Qt6::Widgets
    PRIVATE
    Qt6::Network
)

if(WIN32)
    target_link_libraries(BlueprintEditorCore PRIVATE advapi32)
endif()

set(translation_targets)
if(BUILD_BLUEPRINT_EDITOR)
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
        target_link_libraries(BlueprintEditor PRIVATE Qt6::Network)
        set_target_properties(BlueprintEditor PROPERTIES WIN32_EXECUTABLE TRUE)
        # Omit the argument for local previews, but pass an explicitly empty value for validation.
        set(windows_notices_arg)
        if(DEFINED BLUEPRINT_WINDOWS_NOTICES_FILE)
            set(BLUEPRINT_WINDOWS_NOTICES_FILE "${BLUEPRINT_WINDOWS_NOTICES_FILE}" CACHE FILEPATH
                "Third-party notices text file to include in the Windows preview")
            string(REPLACE ";" "\\;" windows_notices_arg
                "-DBLUEPRINT_WINDOWS_NOTICES_FILE=${BLUEPRINT_WINDOWS_NOTICES_FILE}")
        endif()
        add_custom_target(stage_windows_editor
            COMMAND "${CMAKE_COMMAND}"
                "-Deditor=$<TARGET_FILE:BlueprintEditor>"
                "-Dnode=${BLUEPRINT_NODE_EXECUTABLE}"
                "-Ddeploy=$<TARGET_FILE_DIR:Qt6::Core>/windeployqt.exe"
                "-Ddestination=${PROJECT_BINARY_DIR}/windows-preview"
                ${windows_notices_arg}
                -P "${PROJECT_SOURCE_DIR}/cmake/StageWindowsEditor.cmake"
            DEPENDS BlueprintEditor VERBATIM)
    endif()

    target_link_libraries(BlueprintEditor PRIVATE
        BlueprintEditorCore
    )
    list(APPEND translation_targets BlueprintEditor)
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

if(BUILD_TESTING)
    list(APPEND translation_targets tst_project_history)
    find_package(Qt6 REQUIRED COMPONENTS Test)
    add_subdirectory(tests)
    list(APPEND translation_targets tst_language_switch tst_theme_switch tst_ai_settings_dialog tst_generation_workflow tst_candidate_review_dialog tst_p2c_review_ui tst_editor_theme tst_validation_diagnostics_dialog tst_blueprint_persistence tst_workspace_browser tst_workspace_main_integration tst_blueprint_v2_gui)
endif()

if(translation_targets)
    qt_add_translations(
        TARGETS ${translation_targets}
        SOURCE_TARGETS BlueprintEditorCore
        TS_FILES translations/BlueprintEditor_zh_CN.ts
        RESOURCE_PREFIX "/i18n"
    )
endif()
