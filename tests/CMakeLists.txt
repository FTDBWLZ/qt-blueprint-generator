set(smoke_moc "${CMAKE_CURRENT_BINARY_DIR}/tst_smoke.moc")
set(workspace_main_integration_moc "${CMAKE_CURRENT_BINARY_DIR}/tst_workspace_main_integration.moc")
add_custom_command(OUTPUT "${workspace_main_integration_moc}"
    COMMAND Qt6::moc -o tst_workspace_main_integration.moc "${CMAKE_CURRENT_SOURCE_DIR}/tst_workspace_main_integration.cpp"
    DEPENDS tst_workspace_main_integration.cpp WORKING_DIRECTORY "${CMAKE_CURRENT_BINARY_DIR}" VERBATIM)
qt_add_executable(tst_workspace_main_integration tst_workspace_main_integration.cpp "${workspace_main_integration_moc}")
set_target_properties(tst_workspace_main_integration PROPERTIES AUTOMOC OFF)
target_include_directories(tst_workspace_main_integration PRIVATE "${CMAKE_CURRENT_BINARY_DIR}")
target_link_libraries(tst_workspace_main_integration PRIVATE BlueprintEditorCore Qt6::Test)
add_test(NAME workspace_main_integration COMMAND tst_workspace_main_integration)
set_tests_properties(workspace_main_integration PROPERTIES ENVIRONMENT "QT_QPA_PLATFORM=offscreen"
    ENVIRONMENT_MODIFICATION "PATH=path_list_prepend:$<TARGET_FILE_DIR:Qt6::Core>")

set(workspace_browser_moc "${CMAKE_CURRENT_BINARY_DIR}/tst_workspace_browser.moc")
add_custom_command(OUTPUT "${workspace_browser_moc}"
    COMMAND Qt6::moc -o tst_workspace_browser.moc "${CMAKE_CURRENT_SOURCE_DIR}/tst_workspace_browser.cpp"
    DEPENDS tst_workspace_browser.cpp WORKING_DIRECTORY "${CMAKE_CURRENT_BINARY_DIR}" VERBATIM)
qt_add_executable(tst_workspace_browser tst_workspace_browser.cpp "${workspace_browser_moc}")
set_target_properties(tst_workspace_browser PROPERTIES AUTOMOC OFF)
target_include_directories(tst_workspace_browser PRIVATE "${CMAKE_CURRENT_BINARY_DIR}")
target_link_libraries(tst_workspace_browser PRIVATE BlueprintEditorCore Qt6::Test)
add_test(NAME workspace_browser COMMAND tst_workspace_browser)
set_tests_properties(workspace_browser PROPERTIES ENVIRONMENT "QT_QPA_PLATFORM=offscreen"
    ENVIRONMENT_MODIFICATION "PATH=path_list_prepend:$<TARGET_FILE_DIR:Qt6::Core>")

set(blueprint_project_store_moc "${CMAKE_CURRENT_BINARY_DIR}/tst_blueprint_project_store.moc")
add_custom_command(OUTPUT "${blueprint_project_store_moc}"
    COMMAND Qt6::moc -o tst_blueprint_project_store.moc "${CMAKE_CURRENT_SOURCE_DIR}/tst_blueprint_project_store.cpp"
    DEPENDS tst_blueprint_project_store.cpp WORKING_DIRECTORY "${CMAKE_CURRENT_BINARY_DIR}" VERBATIM)
qt_add_executable(tst_blueprint_project_store tst_blueprint_project_store.cpp
    "${PROJECT_SOURCE_DIR}/src/blueprint/blueprint_project_store.cpp" "${blueprint_project_store_moc}")
set_target_properties(tst_blueprint_project_store PROPERTIES AUTOMOC OFF)
target_include_directories(tst_blueprint_project_store PRIVATE "${CMAKE_CURRENT_BINARY_DIR}")
target_link_libraries(tst_blueprint_project_store PRIVATE BlueprintEditorCore Qt6::Test)
add_test(NAME blueprint_project_store COMMAND tst_blueprint_project_store)
set_tests_properties(blueprint_project_store PROPERTIES ENVIRONMENT "QT_QPA_PLATFORM=offscreen"
    ENVIRONMENT_MODIFICATION "PATH=path_list_prepend:$<TARGET_FILE_DIR:Qt6::Core>")

set(blueprint_persistence_moc "${CMAKE_CURRENT_BINARY_DIR}/tst_blueprint_persistence.moc")
add_custom_command(OUTPUT "${blueprint_persistence_moc}"
    COMMAND Qt6::moc -o tst_blueprint_persistence.moc "${CMAKE_CURRENT_SOURCE_DIR}/tst_blueprint_persistence.cpp"
    DEPENDS tst_blueprint_persistence.cpp WORKING_DIRECTORY "${CMAKE_CURRENT_BINARY_DIR}" VERBATIM)
qt_add_executable(tst_blueprint_persistence tst_blueprint_persistence.cpp "${blueprint_persistence_moc}")
set_target_properties(tst_blueprint_persistence PROPERTIES AUTOMOC OFF)
target_include_directories(tst_blueprint_persistence PRIVATE "${CMAKE_CURRENT_BINARY_DIR}")
target_link_libraries(tst_blueprint_persistence PRIVATE BlueprintEditorCore Qt6::Test)
add_test(NAME blueprint_persistence COMMAND tst_blueprint_persistence)
set_tests_properties(blueprint_persistence PROPERTIES ENVIRONMENT "QT_QPA_PLATFORM=offscreen"
    ENVIRONMENT_MODIFICATION "PATH=path_list_prepend:$<TARGET_FILE_DIR:Qt6::Core>")

set(editor_theme_moc "${CMAKE_CURRENT_BINARY_DIR}/tst_editor_theme.moc")
add_custom_command(OUTPUT "${editor_theme_moc}"
    COMMAND Qt6::moc -o tst_editor_theme.moc "${CMAKE_CURRENT_SOURCE_DIR}/tst_editor_theme.cpp"
    DEPENDS tst_editor_theme.cpp WORKING_DIRECTORY "${CMAKE_CURRENT_BINARY_DIR}" VERBATIM)
qt_add_executable(tst_editor_theme tst_editor_theme.cpp "${editor_theme_moc}")
set_target_properties(tst_editor_theme PROPERTIES AUTOMOC OFF)
target_include_directories(tst_editor_theme PRIVATE "${CMAKE_CURRENT_BINARY_DIR}")
target_link_libraries(tst_editor_theme PRIVATE BlueprintEditorCore Qt6::Test)
add_test(NAME editor_theme COMMAND tst_editor_theme)
set_tests_properties(editor_theme PROPERTIES ENVIRONMENT "QT_QPA_PLATFORM=offscreen"
    ENVIRONMENT_MODIFICATION "PATH=path_list_prepend:$<TARGET_FILE_DIR:Qt6::Core>")

set(generation_workflow_moc "${CMAKE_CURRENT_BINARY_DIR}/tst_generation_workflow.moc")
add_custom_command(OUTPUT "${generation_workflow_moc}"
    COMMAND Qt6::moc -o tst_generation_workflow.moc "${CMAKE_CURRENT_SOURCE_DIR}/tst_generation_workflow.cpp"
    DEPENDS tst_generation_workflow.cpp WORKING_DIRECTORY "${CMAKE_CURRENT_BINARY_DIR}" VERBATIM)
qt_add_executable(tst_generation_workflow tst_generation_workflow.cpp "${generation_workflow_moc}")
set_target_properties(tst_generation_workflow PROPERTIES AUTOMOC OFF)
target_include_directories(tst_generation_workflow PRIVATE "${CMAKE_CURRENT_BINARY_DIR}")
target_link_libraries(tst_generation_workflow PRIVATE BlueprintEditorCore Qt6::Test)
add_test(NAME generation_workflow COMMAND tst_generation_workflow)
set_tests_properties(generation_workflow PROPERTIES ENVIRONMENT "QT_QPA_PLATFORM=offscreen"
    ENVIRONMENT_MODIFICATION "PATH=path_list_prepend:$<TARGET_FILE_DIR:Qt6::Core>")

set(candidate_review_dialog_moc "${CMAKE_CURRENT_BINARY_DIR}/tst_candidate_review_dialog.moc")
add_custom_command(OUTPUT "${candidate_review_dialog_moc}"
    COMMAND Qt6::moc -o tst_candidate_review_dialog.moc "${CMAKE_CURRENT_SOURCE_DIR}/tst_candidate_review_dialog.cpp"
    DEPENDS tst_candidate_review_dialog.cpp WORKING_DIRECTORY "${CMAKE_CURRENT_BINARY_DIR}" VERBATIM)
qt_add_executable(tst_candidate_review_dialog tst_candidate_review_dialog.cpp "${candidate_review_dialog_moc}")
set_target_properties(tst_candidate_review_dialog PROPERTIES AUTOMOC OFF)
target_include_directories(tst_candidate_review_dialog PRIVATE "${CMAKE_CURRENT_BINARY_DIR}")
target_link_libraries(tst_candidate_review_dialog PRIVATE BlueprintEditorCore Qt6::Test)
add_test(NAME candidate_review_dialog COMMAND tst_candidate_review_dialog)
set_tests_properties(candidate_review_dialog PROPERTIES ENVIRONMENT "QT_QPA_PLATFORM=offscreen"
    ENVIRONMENT_MODIFICATION "PATH=path_list_prepend:$<TARGET_FILE_DIR:Qt6::Core>")

set(p2c_review_ui_moc "${CMAKE_CURRENT_BINARY_DIR}/tst_p2c_review_ui.moc")
add_custom_command(OUTPUT "${p2c_review_ui_moc}"
    COMMAND Qt6::moc -o tst_p2c_review_ui.moc "${CMAKE_CURRENT_SOURCE_DIR}/tst_p2c_review_ui.cpp"
    DEPENDS tst_p2c_review_ui.cpp WORKING_DIRECTORY "${CMAKE_CURRENT_BINARY_DIR}" VERBATIM)
qt_add_executable(tst_p2c_review_ui tst_p2c_review_ui.cpp "${p2c_review_ui_moc}")
set_target_properties(tst_p2c_review_ui PROPERTIES AUTOMOC OFF)
target_include_directories(tst_p2c_review_ui PRIVATE "${CMAKE_CURRENT_BINARY_DIR}")
target_link_libraries(tst_p2c_review_ui PRIVATE BlueprintEditorCore Qt6::Test)
target_compile_definitions(tst_p2c_review_ui PRIVATE
    V2_GENERATION_FIXTURE_DIR="${PROJECT_SOURCE_DIR}/tests/fixtures/p2b-qt-generation"
    V2_READER_ENTRY="${reader_output}/tools/schema-contracts/blueprint-reader-cli.js"
    V2_NODE_EXECUTABLE="${BLUEPRINT_NODE_EXECUTABLE}")
if(TARGET blueprint_v2_reader)
    add_dependencies(tst_p2c_review_ui blueprint_v2_reader)
endif()
add_test(NAME p2c_review_ui COMMAND tst_p2c_review_ui)
set_tests_properties(p2c_review_ui PROPERTIES TIMEOUT 300
    ENVIRONMENT "QT_QPA_PLATFORM=offscreen;QT_PLUGIN_PATH=$<TARGET_FILE_DIR:Qt6::Core>/../plugins"
    ENVIRONMENT_MODIFICATION "PATH=path_list_prepend:$<TARGET_FILE_DIR:Qt6::Core>")

set(generation_controller_moc "${CMAKE_CURRENT_BINARY_DIR}/tst_generation_controller.moc")
add_custom_command(OUTPUT "${generation_controller_moc}"
    COMMAND Qt6::moc -o tst_generation_controller.moc "${CMAKE_CURRENT_SOURCE_DIR}/tst_generation_controller.cpp"
    DEPENDS tst_generation_controller.cpp WORKING_DIRECTORY "${CMAKE_CURRENT_BINARY_DIR}" VERBATIM)
qt_add_executable(tst_generation_controller tst_generation_controller.cpp "${generation_controller_moc}")
set_target_properties(tst_generation_controller PROPERTIES AUTOMOC OFF)
target_include_directories(tst_generation_controller PRIVATE "${CMAKE_CURRENT_BINARY_DIR}")
target_link_libraries(tst_generation_controller PRIVATE BlueprintEditorCore Qt6::Test)
add_test(NAME generation_controller COMMAND tst_generation_controller)
set_tests_properties(generation_controller PROPERTIES ENVIRONMENT "QT_QPA_PLATFORM=offscreen"
    ENVIRONMENT_MODIFICATION "PATH=path_list_prepend:$<TARGET_FILE_DIR:Qt6::Core>")

set(generation_regenerate_moc "${CMAKE_CURRENT_BINARY_DIR}/tst_generation_regenerate.moc")
add_custom_command(OUTPUT "${generation_regenerate_moc}"
    COMMAND Qt6::moc -o tst_generation_regenerate.moc "${CMAKE_CURRENT_SOURCE_DIR}/tst_generation_regenerate.cpp"
    DEPENDS tst_generation_regenerate.cpp WORKING_DIRECTORY "${CMAKE_CURRENT_BINARY_DIR}" VERBATIM)
qt_add_executable(tst_generation_regenerate tst_generation_regenerate.cpp "${generation_regenerate_moc}")
set_target_properties(tst_generation_regenerate PROPERTIES AUTOMOC OFF)
target_include_directories(tst_generation_regenerate PRIVATE "${CMAKE_CURRENT_BINARY_DIR}")
target_link_libraries(tst_generation_regenerate PRIVATE BlueprintEditorCore Qt6::Test)
add_test(NAME generation_regenerate COMMAND tst_generation_regenerate)
set_tests_properties(generation_regenerate PROPERTIES ENVIRONMENT "QT_QPA_PLATFORM=offscreen"
    ENVIRONMENT_MODIFICATION "PATH=path_list_prepend:$<TARGET_FILE_DIR:Qt6::Core>")

set(ai_settings_dialog_moc "${CMAKE_CURRENT_BINARY_DIR}/tst_ai_settings_dialog.moc")
add_custom_command(OUTPUT "${ai_settings_dialog_moc}"
    COMMAND Qt6::moc -o tst_ai_settings_dialog.moc
            "${CMAKE_CURRENT_SOURCE_DIR}/tst_ai_settings_dialog.cpp"
    DEPENDS tst_ai_settings_dialog.cpp
    WORKING_DIRECTORY "${CMAKE_CURRENT_BINARY_DIR}"
    VERBATIM)
qt_add_executable(tst_ai_settings_dialog
    tst_ai_settings_dialog.cpp
    "${ai_settings_dialog_moc}")
set_target_properties(tst_ai_settings_dialog PROPERTIES AUTOMOC OFF)
target_include_directories(tst_ai_settings_dialog PRIVATE "${CMAKE_CURRENT_BINARY_DIR}")
target_link_libraries(tst_ai_settings_dialog PRIVATE BlueprintEditorCore Qt6::Network Qt6::Test)
target_compile_definitions(tst_ai_settings_dialog PRIVATE
    AI_SETTINGS_FIXTURE_DIR="${CMAKE_CURRENT_SOURCE_DIR}/fixtures/login-demo")
add_test(NAME ai_settings_dialog COMMAND tst_ai_settings_dialog)
set_tests_properties(ai_settings_dialog PROPERTIES
    ENVIRONMENT "QT_QPA_PLATFORM=offscreen"
    ENVIRONMENT_MODIFICATION "PATH=path_list_prepend:$<TARGET_FILE_DIR:Qt6::Core>")

set(ai_provider_settings_moc "${CMAKE_CURRENT_BINARY_DIR}/tst_ai_provider_settings.moc")
add_custom_command(OUTPUT "${ai_provider_settings_moc}"
    COMMAND Qt6::moc -o tst_ai_provider_settings.moc
            "${CMAKE_CURRENT_SOURCE_DIR}/tst_ai_provider_settings.cpp"
    DEPENDS tst_ai_provider_settings.cpp
    WORKING_DIRECTORY "${CMAKE_CURRENT_BINARY_DIR}"
    VERBATIM)
qt_add_executable(tst_ai_provider_settings
    tst_ai_provider_settings.cpp
    "${ai_provider_settings_moc}")
set_target_properties(tst_ai_provider_settings PROPERTIES AUTOMOC OFF)
target_include_directories(tst_ai_provider_settings PRIVATE "${CMAKE_CURRENT_BINARY_DIR}")
target_link_libraries(tst_ai_provider_settings PRIVATE BlueprintEditorCore Qt6::Test)
add_test(NAME ai_provider_settings COMMAND tst_ai_provider_settings)
set_tests_properties(ai_provider_settings PROPERTIES
    ENVIRONMENT "QT_QPA_PLATFORM=offscreen"
    ENVIRONMENT_MODIFICATION "PATH=path_list_prepend:$<TARGET_FILE_DIR:Qt6::Core>")

set(openai_compatible_client_moc "${CMAKE_CURRENT_BINARY_DIR}/tst_openai_compatible_client.moc")
add_custom_command(OUTPUT "${openai_compatible_client_moc}"
    COMMAND Qt6::moc -o tst_openai_compatible_client.moc
            "${CMAKE_CURRENT_SOURCE_DIR}/tst_openai_compatible_client.cpp"
    DEPENDS tst_openai_compatible_client.cpp
    WORKING_DIRECTORY "${CMAKE_CURRENT_BINARY_DIR}"
    VERBATIM)
qt_add_executable(tst_openai_compatible_client
    tst_openai_compatible_client.cpp
    "${openai_compatible_client_moc}")
set_target_properties(tst_openai_compatible_client PROPERTIES AUTOMOC OFF)
target_include_directories(tst_openai_compatible_client PRIVATE "${CMAKE_CURRENT_BINARY_DIR}")
target_link_libraries(tst_openai_compatible_client PRIVATE BlueprintEditorCore Qt6::Network Qt6::Test)
add_test(NAME openai_compatible_client COMMAND tst_openai_compatible_client)
set_tests_properties(openai_compatible_client PROPERTIES
    ENVIRONMENT "QT_QPA_PLATFORM=offscreen"
    ENVIRONMENT_MODIFICATION "PATH=path_list_prepend:$<TARGET_FILE_DIR:Qt6::Core>")

set(ai_connection_tester_moc "${CMAKE_CURRENT_BINARY_DIR}/tst_ai_connection_tester.moc")
add_custom_command(OUTPUT "${ai_connection_tester_moc}"
    COMMAND Qt6::moc -o tst_ai_connection_tester.moc
            "${CMAKE_CURRENT_SOURCE_DIR}/tst_ai_connection_tester.cpp"
    DEPENDS tst_ai_connection_tester.cpp
    WORKING_DIRECTORY "${CMAKE_CURRENT_BINARY_DIR}"
    VERBATIM)
qt_add_executable(tst_ai_connection_tester
    tst_ai_connection_tester.cpp
    "${ai_connection_tester_moc}")
set_target_properties(tst_ai_connection_tester PROPERTIES AUTOMOC OFF)
target_include_directories(tst_ai_connection_tester PRIVATE "${CMAKE_CURRENT_BINARY_DIR}")
target_link_libraries(tst_ai_connection_tester PRIVATE BlueprintEditorCore Qt6::Test)
add_test(NAME ai_connection_tester COMMAND tst_ai_connection_tester)
set_tests_properties(ai_connection_tester PROPERTIES
    ENVIRONMENT "QT_QPA_PLATFORM=offscreen"
    ENVIRONMENT_MODIFICATION "PATH=path_list_prepend:$<TARGET_FILE_DIR:Qt6::Core>")

set(language_switch_moc "${CMAKE_CURRENT_BINARY_DIR}/tst_language_switch.moc")
add_custom_command(OUTPUT "${language_switch_moc}"
    COMMAND Qt6::moc -o tst_language_switch.moc "${CMAKE_CURRENT_SOURCE_DIR}/tst_language_switch.cpp"
    DEPENDS tst_language_switch.cpp WORKING_DIRECTORY "${CMAKE_CURRENT_BINARY_DIR}" VERBATIM)
qt_add_executable(tst_language_switch tst_language_switch.cpp "${language_switch_moc}")
set_target_properties(tst_language_switch PROPERTIES AUTOMOC OFF)
target_include_directories(tst_language_switch PRIVATE "${CMAKE_CURRENT_BINARY_DIR}")
target_link_libraries(tst_language_switch PRIVATE BlueprintEditorCore Qt6::Test)
add_test(NAME language_switch COMMAND tst_language_switch)
set_tests_properties(language_switch PROPERTIES ENVIRONMENT "QT_QPA_PLATFORM=offscreen"
    ENVIRONMENT_MODIFICATION "PATH=path_list_prepend:$<TARGET_FILE_DIR:Qt6::Core>")

set(theme_switch_moc "${CMAKE_CURRENT_BINARY_DIR}/tst_theme_switch.moc")
add_custom_command(OUTPUT "${theme_switch_moc}"
    COMMAND Qt6::moc -o tst_theme_switch.moc "${CMAKE_CURRENT_SOURCE_DIR}/tst_theme_switch.cpp"
    DEPENDS tst_theme_switch.cpp WORKING_DIRECTORY "${CMAKE_CURRENT_BINARY_DIR}" VERBATIM)
qt_add_executable(tst_theme_switch tst_theme_switch.cpp "${theme_switch_moc}")
set_target_properties(tst_theme_switch PROPERTIES AUTOMOC OFF)
target_include_directories(tst_theme_switch PRIVATE "${CMAKE_CURRENT_BINARY_DIR}")
target_link_libraries(tst_theme_switch PRIVATE BlueprintEditorCore Qt6::Test)
add_test(NAME theme_switch COMMAND tst_theme_switch)
set_tests_properties(theme_switch PROPERTIES ENVIRONMENT "QT_QPA_PLATFORM=offscreen"
    ENVIRONMENT_MODIFICATION "PATH=path_list_prepend:$<TARGET_FILE_DIR:Qt6::Core>")

set(end_to_end_moc "${CMAKE_CURRENT_BINARY_DIR}/tst_end_to_end.moc")
add_custom_command(OUTPUT "${end_to_end_moc}"
    COMMAND Qt6::moc -o tst_end_to_end.moc "${CMAKE_CURRENT_SOURCE_DIR}/tst_end_to_end.cpp"
    DEPENDS tst_end_to_end.cpp WORKING_DIRECTORY "${CMAKE_CURRENT_BINARY_DIR}" VERBATIM)
qt_add_executable(tst_end_to_end tst_end_to_end.cpp "${end_to_end_moc}")
set_target_properties(tst_end_to_end PROPERTIES AUTOMOC OFF)
target_include_directories(tst_end_to_end PRIVATE "${CMAKE_CURRENT_BINARY_DIR}")
target_link_libraries(tst_end_to_end PRIVATE BlueprintEditorCore Qt6::Test)
target_compile_definitions(tst_end_to_end PRIVATE
    TASK10_FIXTURE_DIR="${CMAKE_CURRENT_SOURCE_DIR}/fixtures/login-demo"
    TASK10_CMAKE_COMMAND="${CMAKE_COMMAND}"
    TASK10_CTEST_COMMAND="${CMAKE_CTEST_COMMAND}"
    TASK10_CMAKE_GENERATOR="${CMAKE_GENERATOR}"
    TASK10_MAKE_PROGRAM="${CMAKE_MAKE_PROGRAM}"
    TASK10_CXX_COMPILER="${CMAKE_CXX_COMPILER}"
    TASK10_QT_CMAKE_DIR="${Qt6_DIR}")
add_test(NAME end_to_end COMMAND tst_end_to_end)
set_tests_properties(end_to_end PROPERTIES TIMEOUT 300
    ENVIRONMENT "QT_QPA_PLATFORM=offscreen"
    ENVIRONMENT_MODIFICATION "PATH=path_list_prepend:$<TARGET_FILE_DIR:Qt6::Core>")

set(project_exporter_moc "${CMAKE_CURRENT_BINARY_DIR}/tst_project_exporter.moc")
add_custom_command(OUTPUT "${project_exporter_moc}"
    COMMAND Qt6::moc -o tst_project_exporter.moc "${CMAKE_CURRENT_SOURCE_DIR}/tst_project_exporter.cpp"
    DEPENDS tst_project_exporter.cpp WORKING_DIRECTORY "${CMAKE_CURRENT_BINARY_DIR}" VERBATIM)
qt_add_executable(tst_project_exporter tst_project_exporter.cpp "${project_exporter_moc}")
set_target_properties(tst_project_exporter PROPERTIES AUTOMOC OFF)
target_include_directories(tst_project_exporter PRIVATE "${CMAKE_CURRENT_BINARY_DIR}")
target_link_libraries(tst_project_exporter PRIVATE BlueprintEditorCore Qt6::Test)
target_compile_definitions(tst_project_exporter PRIVATE
    TASK9_CMAKE_COMMAND="${CMAKE_COMMAND}"
    TASK9_CMAKE_GENERATOR="${CMAKE_GENERATOR}"
    TASK9_MAKE_PROGRAM="${CMAKE_MAKE_PROGRAM}"
    TASK9_CXX_COMPILER="${CMAKE_CXX_COMPILER}"
    TASK9_QT_CMAKE_DIR="${Qt6_DIR}")
add_test(NAME project_exporter COMMAND tst_project_exporter)
set_tests_properties(project_exporter PROPERTIES ENVIRONMENT "QT_QPA_PLATFORM=offscreen"
    ENVIRONMENT_MODIFICATION "PATH=path_list_prepend:$<TARGET_FILE_DIR:Qt6::Core>")

set(external_code_importer_moc "${CMAKE_CURRENT_BINARY_DIR}/tst_external_code_importer.moc")
add_custom_command(OUTPUT "${external_code_importer_moc}"
    COMMAND Qt6::moc -o tst_external_code_importer.moc "${CMAKE_CURRENT_SOURCE_DIR}/tst_external_code_importer.cpp"
    DEPENDS tst_external_code_importer.cpp WORKING_DIRECTORY "${CMAKE_CURRENT_BINARY_DIR}" VERBATIM)
qt_add_executable(tst_external_code_importer tst_external_code_importer.cpp "${external_code_importer_moc}")
set_target_properties(tst_external_code_importer PROPERTIES AUTOMOC OFF)
target_include_directories(tst_external_code_importer PRIVATE "${CMAKE_CURRENT_BINARY_DIR}")
target_link_libraries(tst_external_code_importer PRIVATE BlueprintEditorCore Qt6::Test)
add_test(NAME external_code_importer COMMAND tst_external_code_importer)
set_tests_properties(external_code_importer PROPERTIES ENVIRONMENT "QT_QPA_PLATFORM=offscreen"
    ENVIRONMENT_MODIFICATION "PATH=path_list_prepend:$<TARGET_FILE_DIR:Qt6::Core>")

set(project_scaffolder_moc "${CMAKE_CURRENT_BINARY_DIR}/tst_project_scaffolder.moc")
add_custom_command(OUTPUT "${project_scaffolder_moc}"
    COMMAND Qt6::moc -o tst_project_scaffolder.moc "${CMAKE_CURRENT_SOURCE_DIR}/tst_project_scaffolder.cpp"
    DEPENDS tst_project_scaffolder.cpp WORKING_DIRECTORY "${CMAKE_CURRENT_BINARY_DIR}" VERBATIM)
qt_add_executable(tst_project_scaffolder tst_project_scaffolder.cpp "${project_scaffolder_moc}")
set_target_properties(tst_project_scaffolder PROPERTIES AUTOMOC OFF)
target_include_directories(tst_project_scaffolder PRIVATE "${CMAKE_CURRENT_BINARY_DIR}")
target_link_libraries(tst_project_scaffolder PRIVATE BlueprintEditorCore Qt6::Test)
target_compile_definitions(tst_project_scaffolder PRIVATE
    TASK7_CMAKE_COMMAND="${CMAKE_COMMAND}"
    TASK7_CMAKE_GENERATOR="${CMAKE_GENERATOR}"
    TASK7_MAKE_PROGRAM="${CMAKE_MAKE_PROGRAM}"
    TASK7_CXX_COMPILER="${CMAKE_CXX_COMPILER}"
    TASK7_QT_CMAKE_DIR="${Qt6_DIR}")
add_test(NAME project_scaffolder COMMAND tst_project_scaffolder)
set_tests_properties(project_scaffolder PROPERTIES ENVIRONMENT "QT_QPA_PLATFORM=offscreen"
    ENVIRONMENT_MODIFICATION "PATH=path_list_prepend:$<TARGET_FILE_DIR:Qt6::Core>")

add_custom_command(
    OUTPUT "${smoke_moc}"
    COMMAND Qt6::moc -o tst_smoke.moc "${CMAKE_CURRENT_SOURCE_DIR}/tst_smoke.cpp"
    DEPENDS tst_smoke.cpp
    WORKING_DIRECTORY "${CMAKE_CURRENT_BINARY_DIR}"
    VERBATIM
)

qt_add_executable(tst_smoke
    tst_smoke.cpp
    "${smoke_moc}"
)

set_target_properties(tst_smoke PROPERTIES
    AUTOMOC OFF
)

target_include_directories(tst_smoke PRIVATE
    "${CMAKE_CURRENT_BINARY_DIR}"
)

target_link_libraries(tst_smoke PRIVATE
    BlueprintEditorCore
    Qt6::Test
)

add_test(NAME smoke COMMAND tst_smoke)

set_tests_properties(smoke PROPERTIES
    ENVIRONMENT "QT_QPA_PLATFORM=offscreen"
    ENVIRONMENT_MODIFICATION "PATH=path_list_prepend:$<TARGET_FILE_DIR:Qt6::Core>"
)

set(blueprint_document_moc "${CMAKE_CURRENT_BINARY_DIR}/tst_blueprint_document.moc")

add_custom_command(
    OUTPUT "${blueprint_document_moc}"
    COMMAND Qt6::moc -o tst_blueprint_document.moc "${CMAKE_CURRENT_SOURCE_DIR}/tst_blueprint_document.cpp"
    DEPENDS tst_blueprint_document.cpp
    WORKING_DIRECTORY "${CMAKE_CURRENT_BINARY_DIR}"
    VERBATIM
)

qt_add_executable(tst_blueprint_document
    tst_blueprint_document.cpp
    "${blueprint_document_moc}"
)

set_target_properties(tst_blueprint_document PROPERTIES
    AUTOMOC OFF
)

target_include_directories(tst_blueprint_document PRIVATE
    "${CMAKE_CURRENT_BINARY_DIR}"
)

target_link_libraries(tst_blueprint_document PRIVATE
    BlueprintEditorCore
    Qt6::Test
)

add_test(NAME blueprint_document COMMAND tst_blueprint_document)

set_tests_properties(blueprint_document PROPERTIES
    ENVIRONMENT "QT_QPA_PLATFORM=offscreen"
    ENVIRONMENT_MODIFICATION "PATH=path_list_prepend:$<TARGET_FILE_DIR:Qt6::Core>"
)

set(blueprint_validator_moc "${CMAKE_CURRENT_BINARY_DIR}/tst_blueprint_validator.moc")

add_custom_command(
    OUTPUT "${blueprint_validator_moc}"
    COMMAND Qt6::moc -o tst_blueprint_validator.moc "${CMAKE_CURRENT_SOURCE_DIR}/tst_blueprint_validator.cpp"
    DEPENDS tst_blueprint_validator.cpp
    WORKING_DIRECTORY "${CMAKE_CURRENT_BINARY_DIR}"
    VERBATIM
)

qt_add_executable(tst_blueprint_validator
    tst_blueprint_validator.cpp
    "${blueprint_validator_moc}"
)

set_target_properties(tst_blueprint_validator PROPERTIES
    AUTOMOC OFF
)

target_include_directories(tst_blueprint_validator PRIVATE
    "${CMAKE_CURRENT_BINARY_DIR}"
)

target_link_libraries(tst_blueprint_validator PRIVATE
    BlueprintEditorCore
    Qt6::Test
)

add_test(NAME blueprint_validator COMMAND tst_blueprint_validator)

set_tests_properties(blueprint_validator PROPERTIES
    ENVIRONMENT "QT_QPA_PLATFORM=offscreen"
    ENVIRONMENT_MODIFICATION "PATH=path_list_prepend:$<TARGET_FILE_DIR:Qt6::Core>"
)

set(ir_compiler_moc "${CMAKE_CURRENT_BINARY_DIR}/tst_ir_compiler.moc")

add_custom_command(
    OUTPUT "${ir_compiler_moc}"
    COMMAND Qt6::moc -o tst_ir_compiler.moc "${CMAKE_CURRENT_SOURCE_DIR}/tst_ir_compiler.cpp"
    DEPENDS tst_ir_compiler.cpp
    WORKING_DIRECTORY "${CMAKE_CURRENT_BINARY_DIR}"
    VERBATIM
)

qt_add_executable(tst_ir_compiler
    tst_ir_compiler.cpp
    "${PROJECT_SOURCE_DIR}/src/blueprint/blueprint_project_store.cpp"
    "${ir_compiler_moc}"
)

set_target_properties(tst_ir_compiler PROPERTIES
    AUTOMOC OFF
)

target_include_directories(tst_ir_compiler PRIVATE
    "${CMAKE_CURRENT_BINARY_DIR}"
)

target_link_libraries(tst_ir_compiler PRIVATE
    BlueprintEditorCore
    Qt6::Test
)

add_test(NAME ir_compiler COMMAND tst_ir_compiler)

set_tests_properties(ir_compiler PROPERTIES
    ENVIRONMENT "QT_QPA_PLATFORM=offscreen"
    ENVIRONMENT_MODIFICATION "PATH=path_list_prepend:$<TARGET_FILE_DIR:Qt6::Core>"
)

set(prompt_compiler_moc "${CMAKE_CURRENT_BINARY_DIR}/tst_prompt_compiler.moc")

add_custom_command(
    OUTPUT "${prompt_compiler_moc}"
    COMMAND Qt6::moc -o tst_prompt_compiler.moc "${CMAKE_CURRENT_SOURCE_DIR}/tst_prompt_compiler.cpp"
    DEPENDS tst_prompt_compiler.cpp
    WORKING_DIRECTORY "${CMAKE_CURRENT_BINARY_DIR}"
    VERBATIM
)

qt_add_executable(tst_prompt_compiler
    tst_prompt_compiler.cpp
    "${prompt_compiler_moc}"
)

set_target_properties(tst_prompt_compiler PROPERTIES
    AUTOMOC OFF
)

target_include_directories(tst_prompt_compiler PRIVATE
    "${CMAKE_CURRENT_BINARY_DIR}"
)

target_link_libraries(tst_prompt_compiler PRIVATE
    BlueprintEditorCore
    Qt6::Test
)

add_test(NAME prompt_compiler COMMAND tst_prompt_compiler)

set_tests_properties(prompt_compiler PROPERTIES
    ENVIRONMENT "QT_QPA_PLATFORM=offscreen"
    ENVIRONMENT_MODIFICATION "PATH=path_list_prepend:$<TARGET_FILE_DIR:Qt6::Core>"
)

set(generation_service_moc "${CMAKE_CURRENT_BINARY_DIR}/tst_generation_service.moc")

add_custom_command(
    OUTPUT "${generation_service_moc}"
    COMMAND Qt6::moc -o tst_generation_service.moc "${CMAKE_CURRENT_SOURCE_DIR}/tst_generation_service.cpp"
    DEPENDS tst_generation_service.cpp
    WORKING_DIRECTORY "${CMAKE_CURRENT_BINARY_DIR}"
    VERBATIM
)

qt_add_executable(tst_generation_service
    tst_generation_service.cpp
    "${generation_service_moc}"
)

set_target_properties(tst_generation_service PROPERTIES
    AUTOMOC OFF
)

target_include_directories(tst_generation_service PRIVATE
    "${CMAKE_CURRENT_BINARY_DIR}"
)

target_link_libraries(tst_generation_service PRIVATE
    BlueprintEditorCore
    Qt6::Network
    Qt6::Test
)

add_test(NAME generation_service COMMAND tst_generation_service)

set_tests_properties(generation_service PROPERTIES
    ENVIRONMENT "QT_QPA_PLATFORM=offscreen"
    ENVIRONMENT_MODIFICATION "PATH=path_list_prepend:$<TARGET_FILE_DIR:Qt6::Core>"
)

set(manual_ai_integration_moc "${CMAKE_CURRENT_BINARY_DIR}/tst_manual_ai_integration.moc")
add_custom_command(
    OUTPUT "${manual_ai_integration_moc}"
    COMMAND Qt6::moc -o tst_manual_ai_integration.moc
            "${CMAKE_CURRENT_SOURCE_DIR}/tst_manual_ai_integration.cpp"
    DEPENDS tst_manual_ai_integration.cpp
    WORKING_DIRECTORY "${CMAKE_CURRENT_BINARY_DIR}"
    VERBATIM
)
qt_add_executable(tst_manual_ai_integration
    tst_manual_ai_integration.cpp
    "${PROJECT_SOURCE_DIR}/tools/manual_ai_integration_support.cpp"
    "${manual_ai_integration_moc}"
)
set_target_properties(tst_manual_ai_integration PROPERTIES AUTOMOC OFF)
target_include_directories(tst_manual_ai_integration PRIVATE
    "${PROJECT_SOURCE_DIR}"
    "${CMAKE_CURRENT_BINARY_DIR}"
)
target_link_libraries(tst_manual_ai_integration PRIVATE BlueprintEditorCore Qt6::Test)
add_test(NAME manual_ai_integration_offline COMMAND tst_manual_ai_integration)
set_tests_properties(manual_ai_integration_offline PROPERTIES
    ENVIRONMENT "QT_QPA_PLATFORM=offscreen"
    ENVIRONMENT_MODIFICATION "PATH=path_list_prepend:$<TARGET_FILE_DIR:Qt6::Core>"
)
foreach(runtime_test IN ITEMS runtime_assembly runtime_end_to_end)
    set(runtime_moc "${CMAKE_CURRENT_BINARY_DIR}/tst_${runtime_test}.moc")
    add_custom_command(OUTPUT "${runtime_moc}"
        COMMAND Qt6::moc -o "tst_${runtime_test}.moc" "${CMAKE_CURRENT_SOURCE_DIR}/tst_${runtime_test}.cpp"
        DEPENDS "tst_${runtime_test}.cpp" WORKING_DIRECTORY "${CMAKE_CURRENT_BINARY_DIR}" VERBATIM)
    qt_add_executable(tst_${runtime_test} "tst_${runtime_test}.cpp" "${runtime_moc}")
    set_target_properties(tst_${runtime_test} PROPERTIES AUTOMOC OFF)
    target_include_directories(tst_${runtime_test} PRIVATE "${CMAKE_CURRENT_BINARY_DIR}")
    target_link_libraries(tst_${runtime_test} PRIVATE BlueprintEditorCore Qt6::Test)
    target_compile_definitions(tst_${runtime_test} PRIVATE
        RUNTIME_FIXTURE_DIR="${CMAKE_CURRENT_SOURCE_DIR}/fixtures/runtime-linear"
        RUNTIME_CMAKE_COMMAND="${CMAKE_COMMAND}"
        RUNTIME_CTEST_COMMAND="${CMAKE_CTEST_COMMAND}"
        RUNTIME_CMAKE_GENERATOR="${CMAKE_GENERATOR}"
        RUNTIME_MAKE_PROGRAM="${CMAKE_MAKE_PROGRAM}"
        RUNTIME_CXX_COMPILER="${CMAKE_CXX_COMPILER}"
        RUNTIME_QT_CMAKE_DIR="${Qt6_DIR}")
    add_test(NAME ${runtime_test} COMMAND tst_${runtime_test})
    set_tests_properties(${runtime_test} PROPERTIES TIMEOUT 600
        ENVIRONMENT "QT_QPA_PLATFORM=offscreen"
        ENVIRONMENT_MODIFICATION "PATH=path_list_prepend:$<TARGET_FILE_DIR:Qt6::Core>")
endforeach()
qt_add_executable(tst_blueprint_v2_canvas tst_blueprint_v2_canvas.cpp)
target_link_libraries(tst_blueprint_v2_canvas PRIVATE BlueprintEditorCore Qt6::Test)
if(TARGET blueprint_v2_reader)
    add_dependencies(tst_blueprint_v2_canvas blueprint_v2_reader)
    target_compile_definitions(tst_blueprint_v2_canvas PRIVATE
        V2_EDITOR_TRUST_FILE="${PROJECT_SOURCE_DIR}/examples/blueprint-v2-editor/trust.json"
        V2_READER_ENTRY="${reader_output}/tools/schema-contracts/blueprint-reader-cli.js"
        V2_NODE_EXECUTABLE="${BLUEPRINT_NODE_EXECUTABLE}")
endif()
add_test(NAME blueprint_v2_canvas COMMAND tst_blueprint_v2_canvas -o "${CMAKE_CURRENT_BINARY_DIR}/blueprint_v2_canvas-qt.txt,txt")
set_tests_properties(blueprint_v2_canvas PROPERTIES TIMEOUT 120 ENVIRONMENT "QT_QPA_PLATFORM=offscreen"
    ENVIRONMENT_MODIFICATION "PATH=path_list_prepend:$<TARGET_FILE_DIR:Qt6::Core>")

qt_add_executable(tst_blueprint_v2_router tst_blueprint_v2_router.cpp)
target_link_libraries(tst_blueprint_v2_router PRIVATE BlueprintEditorCore Qt6::Test)
add_test(NAME blueprint_v2_router COMMAND tst_blueprint_v2_router)
set_tests_properties(blueprint_v2_router PROPERTIES ENVIRONMENT "QT_QPA_PLATFORM=offscreen"
    ENVIRONMENT_MODIFICATION "PATH=path_list_prepend:$<TARGET_FILE_DIR:Qt6::Core>")

qt_add_executable(tst_blueprint_v2_layout tst_blueprint_v2_layout.cpp)
target_link_libraries(tst_blueprint_v2_layout PRIVATE BlueprintEditorCore Qt6::Test)
add_test(NAME blueprint_v2_layout COMMAND tst_blueprint_v2_layout)
set_tests_properties(blueprint_v2_layout PROPERTIES ENVIRONMENT "QT_QPA_PLATFORM=offscreen"
    ENVIRONMENT_MODIFICATION "PATH=path_list_prepend:$<TARGET_FILE_DIR:Qt6::Core>")

set(v2_gui_moc "${CMAKE_CURRENT_BINARY_DIR}/tst_blueprint_v2_gui.moc")
add_custom_command(OUTPUT "${v2_gui_moc}"
    COMMAND Qt6::moc -o tst_blueprint_v2_gui.moc "${CMAKE_CURRENT_SOURCE_DIR}/tst_blueprint_v2_gui.cpp"
    DEPENDS tst_blueprint_v2_gui.cpp WORKING_DIRECTORY "${CMAKE_CURRENT_BINARY_DIR}" VERBATIM)
qt_add_executable(tst_blueprint_v2_gui tst_blueprint_v2_gui.cpp "${v2_gui_moc}")
set_target_properties(tst_blueprint_v2_gui PROPERTIES AUTOMOC OFF)
target_include_directories(tst_blueprint_v2_gui PRIVATE "${CMAKE_CURRENT_BINARY_DIR}")
target_link_libraries(tst_blueprint_v2_gui PRIVATE BlueprintEditorCore Qt6::Test)
target_compile_definitions(tst_blueprint_v2_gui PRIVATE
    V2_FIXTURE_DIR="${PROJECT_SOURCE_DIR}/tests/fixtures/plugin-descriptors"
    V2_GENERATION_FIXTURE_DIR="${PROJECT_SOURCE_DIR}/tests/fixtures/p2b-qt-generation"
    V2_READER_ENTRY="${reader_output}/tools/schema-contracts/blueprint-reader-cli.js"
    V2_NODE_EXECUTABLE="${BLUEPRINT_NODE_EXECUTABLE}"
    RUNTIME_CMAKE_COMMAND="${CMAKE_COMMAND}"
    RUNTIME_CMAKE_GENERATOR="${CMAKE_GENERATOR}"
    RUNTIME_MAKE_PROGRAM="${CMAKE_MAKE_PROGRAM}"
    RUNTIME_CXX_COMPILER="${CMAKE_CXX_COMPILER}"
    RUNTIME_QT_CMAKE_DIR="${Qt6_DIR}")
if(TARGET blueprint_v2_reader)
    add_dependencies(tst_blueprint_v2_gui blueprint_v2_reader)
endif()
add_test(NAME blueprint_v2_gui COMMAND tst_blueprint_v2_gui
    -o "${CMAKE_CURRENT_BINARY_DIR}/blueprint_v2_gui-qt.txt,txt")
set_tests_properties(blueprint_v2_gui PROPERTIES TIMEOUT 600 ENVIRONMENT "QT_QPA_PLATFORM=offscreen;QT_PLUGIN_PATH=$<TARGET_FILE_DIR:Qt6::Core>/../plugins"
    ENVIRONMENT_MODIFICATION "PATH=path_list_prepend:$<TARGET_FILE_DIR:Qt6::Core>")

qt_add_executable(tst_blueprint_v2_project tst_blueprint_v2_project.cpp)
target_link_libraries(tst_blueprint_v2_project PRIVATE BlueprintEditorCore Qt6::Test)
target_compile_definitions(tst_blueprint_v2_project PRIVATE
    V2_GENERATION_FIXTURE_DIR="${PROJECT_SOURCE_DIR}/tests/fixtures/p2b-qt-generation"
    V2_READER_ENTRY="${reader_output}/tools/schema-contracts/blueprint-reader-cli.js"
    V2_NODE_EXECUTABLE="${BLUEPRINT_NODE_EXECUTABLE}")
if(TARGET blueprint_v2_reader)
    add_dependencies(tst_blueprint_v2_project blueprint_v2_reader)
endif()
add_test(NAME blueprint_v2_project COMMAND tst_blueprint_v2_project -o "${CMAKE_CURRENT_BINARY_DIR}/blueprint_v2_project-qt.txt,txt")
set_tests_properties(blueprint_v2_project PROPERTIES TIMEOUT 300 ENVIRONMENT "QT_QPA_PLATFORM=offscreen;QT_PLUGIN_PATH=$<TARGET_FILE_DIR:Qt6::Core>/../plugins"
    ENVIRONMENT_MODIFICATION "PATH=path_list_prepend:$<TARGET_FILE_DIR:Qt6::Core>")

qt_add_executable(tst_blueprint_v2_runtime tst_blueprint_v2_runtime.cpp)
target_link_libraries(tst_blueprint_v2_runtime PRIVATE BlueprintEditorCore Qt6::Test)
target_compile_definitions(tst_blueprint_v2_runtime PRIVATE
    V2_GENERATION_FIXTURE_DIR="${PROJECT_SOURCE_DIR}/tests/fixtures/p2b-qt-generation"
    V2_READER_ENTRY="${reader_output}/tools/schema-contracts/blueprint-reader-cli.js"
    V2_NODE_EXECUTABLE="${BLUEPRINT_NODE_EXECUTABLE}")
if(TARGET blueprint_v2_reader)
    add_dependencies(tst_blueprint_v2_runtime blueprint_v2_reader)
endif()
add_test(NAME blueprint_v2_runtime COMMAND tst_blueprint_v2_runtime
    -o "${CMAKE_CURRENT_BINARY_DIR}/blueprint_v2_runtime-qt.txt,txt")
set_tests_properties(blueprint_v2_runtime PROPERTIES TIMEOUT 120
    ENVIRONMENT_MODIFICATION "PATH=path_list_prepend:$<TARGET_FILE_DIR:Qt6::Core>")

qt_add_executable(tst_p2d_editor_integration tst_p2d_editor_integration.cpp)
target_link_libraries(tst_p2d_editor_integration PRIVATE BlueprintEditorCore Qt6::Test)
target_compile_definitions(tst_p2d_editor_integration PRIVATE
    V2_GENERATION_FIXTURE_DIR="${PROJECT_SOURCE_DIR}/tests/fixtures/p2b-qt-generation"
    V2_READER_ENTRY="${reader_output}/tools/schema-contracts/blueprint-reader-cli.js"
    V2_FIXTURE_DIR="${PROJECT_SOURCE_DIR}/tests/fixtures/plugin-descriptors"
    V2_EDITOR_TRUST_FILE="${PROJECT_SOURCE_DIR}/examples/blueprint-v2-editor/trust.json"
    V2_NODE_EXECUTABLE="${BLUEPRINT_NODE_EXECUTABLE}")
if(TARGET blueprint_v2_reader)
    add_dependencies(tst_p2d_editor_integration blueprint_v2_reader)
endif()
add_test(NAME p2d_editor_integration COMMAND tst_p2d_editor_integration -o "${CMAKE_CURRENT_BINARY_DIR}/p2d_editor_integration-qt.txt,txt")
set_tests_properties(p2d_editor_integration PROPERTIES TIMEOUT 300 ENVIRONMENT "QT_QPA_PLATFORM=offscreen;QT_PLUGIN_PATH=$<TARGET_FILE_DIR:Qt6::Core>/../plugins"
    ENVIRONMENT_MODIFICATION "PATH=path_list_prepend:$<TARGET_FILE_DIR:Qt6::Core>")

qt_add_executable(tst_blueprint_suggestions tst_blueprint_suggestions.cpp)
target_link_libraries(tst_blueprint_suggestions PRIVATE BlueprintEditorCore Qt6::Test)
target_compile_definitions(tst_blueprint_suggestions PRIVATE
    V2_READER_ENTRY="${reader_output}/tools/schema-contracts/blueprint-reader-cli.js"
    V2_EDITOR_TRUST_FILE="${PROJECT_SOURCE_DIR}/examples/blueprint-v2-editor/trust.json"
    V2_NODE_EXECUTABLE="${BLUEPRINT_NODE_EXECUTABLE}")
if(TARGET blueprint_v2_reader)
    add_dependencies(tst_blueprint_suggestions blueprint_v2_reader)
endif()
add_test(NAME blueprint_suggestions COMMAND tst_blueprint_suggestions -o "${CMAKE_CURRENT_BINARY_DIR}/blueprint_suggestions-qt.txt,txt")
set_tests_properties(blueprint_suggestions PROPERTIES TIMEOUT 300 ENVIRONMENT "QT_QPA_PLATFORM=offscreen;QT_PLUGIN_PATH=$<TARGET_FILE_DIR:Qt6::Core>/../plugins"
    ENVIRONMENT_MODIFICATION "PATH=path_list_prepend:$<TARGET_FILE_DIR:Qt6::Core>")

set(review_store_moc "${CMAKE_CURRENT_BINARY_DIR}/tst_review_store.moc")
add_custom_command(OUTPUT "${review_store_moc}"
    COMMAND Qt6::moc -o tst_review_store.moc "${CMAKE_CURRENT_SOURCE_DIR}/tst_review_store.cpp"
    DEPENDS tst_review_store.cpp WORKING_DIRECTORY "${CMAKE_CURRENT_BINARY_DIR}" VERBATIM)
qt_add_executable(tst_review_store tst_review_store.cpp "${review_store_moc}")
set_target_properties(tst_review_store PROPERTIES AUTOMOC OFF)
target_include_directories(tst_review_store PRIVATE "${CMAKE_CURRENT_BINARY_DIR}")
target_link_libraries(tst_review_store PRIVATE BlueprintEditorCore Qt6::Test)
add_test(NAME review_store COMMAND tst_review_store)
set_tests_properties(review_store PROPERTIES ENVIRONMENT "QT_QPA_PLATFORM=offscreen"
    ENVIRONMENT_MODIFICATION "PATH=path_list_prepend:$<TARGET_FILE_DIR:Qt6::Core>")

# Real Reader integration for single-editor lifecycle, review, workspace and theme tests.
foreach(single_editor_test IN ITEMS blueprint_persistence workspace_main_integration generation_workflow theme_switch)
    target_compile_definitions(tst_${single_editor_test} PRIVATE
        V2_GENERATION_FIXTURE_DIR="${PROJECT_SOURCE_DIR}/tests/fixtures/p2b-qt-generation"
        V2_READER_ENTRY="${reader_output}/tools/schema-contracts/blueprint-reader-cli.js"
        V2_NODE_EXECUTABLE="${BLUEPRINT_NODE_EXECUTABLE}")
    if(TARGET blueprint_v2_reader)
        add_dependencies(tst_${single_editor_test} blueprint_v2_reader)
    endif()
    set_tests_properties(${single_editor_test} PROPERTIES TIMEOUT 300)
endforeach()
# Project switching, Reader restarts and real filesystem checks share one process.
# Keep individual operation deadlines intact on slower Windows builders.
set_tests_properties(blueprint_persistence PROPERTIES TIMEOUT 600)
add_test(NAME blueprint_v2_canvas_fractional_dpi COMMAND tst_blueprint_v2_canvas
    -o "${CMAKE_CURRENT_BINARY_DIR}/blueprint_v2_canvas_fractional_dpi-qt.txt,txt")
set_tests_properties(blueprint_v2_canvas_fractional_dpi PROPERTIES TIMEOUT 180
    ENVIRONMENT "QT_QPA_PLATFORM=offscreen;QT_SCALE_FACTOR=1.25;QT_PLUGIN_PATH=$<TARGET_FILE_DIR:Qt6::Core>/../plugins"
    ENVIRONMENT_MODIFICATION "PATH=path_list_prepend:$<TARGET_FILE_DIR:Qt6::Core>")

set(validation_diagnostics_dialog_moc
    "${CMAKE_CURRENT_BINARY_DIR}/tst_validation_diagnostics_dialog.moc")

add_custom_command(
    OUTPUT "${validation_diagnostics_dialog_moc}"
    COMMAND Qt6::moc -o tst_validation_diagnostics_dialog.moc
            "${CMAKE_CURRENT_SOURCE_DIR}/tst_validation_diagnostics_dialog.cpp"
    DEPENDS tst_validation_diagnostics_dialog.cpp
    WORKING_DIRECTORY "${CMAKE_CURRENT_BINARY_DIR}"
    VERBATIM
)

qt_add_executable(tst_validation_diagnostics_dialog
    tst_validation_diagnostics_dialog.cpp
    "${validation_diagnostics_dialog_moc}"
)

set_target_properties(tst_validation_diagnostics_dialog PROPERTIES AUTOMOC OFF)
target_include_directories(tst_validation_diagnostics_dialog
    PRIVATE "${CMAKE_CURRENT_BINARY_DIR}")
target_link_libraries(tst_validation_diagnostics_dialog PRIVATE BlueprintEditorCore Qt6::Test)

add_test(NAME validation_diagnostics_dialog COMMAND tst_validation_diagnostics_dialog)
set_tests_properties(validation_diagnostics_dialog PROPERTIES
    ENVIRONMENT "QT_QPA_PLATFORM=offscreen"
    ENVIRONMENT_MODIFICATION "PATH=path_list_prepend:$<TARGET_FILE_DIR:Qt6::Core>"
)

qt_add_executable(tst_runtime_launcher tst_runtime_launcher.cpp)
target_link_libraries(tst_runtime_launcher PRIVATE BlueprintEditorCore Qt6::Test)
add_test(NAME runtime_launcher COMMAND tst_runtime_launcher
    -o "${CMAKE_CURRENT_BINARY_DIR}/runtime_launcher-qt.txt,txt")
set_tests_properties(runtime_launcher PROPERTIES TIMEOUT 60
    ENVIRONMENT "QT_QPA_PLATFORM=offscreen"
    ENVIRONMENT_MODIFICATION "PATH=path_list_prepend:$<TARGET_FILE_DIR:Qt6::Core>")

add_test(NAME reader_dependencies
    COMMAND "${CMAKE_COMMAND}" "-Dnode=${BLUEPRINT_NODE_EXECUTABLE}"
        "-Dcheck=${reader_check}" -P "${CMAKE_CURRENT_SOURCE_DIR}/reader_dependencies.cmake")
