include(Catch)

# tools/build.ps1 leaves out the tests with the label `programs`, which start a program.

add_executable(dwso_base_tests
    base/error_test.cpp
    base/file_test.cpp
    base/lowercase_test.cpp
    base/paths_test.cpp
    base/thread_check_test.cpp
    base/thread_test.cpp
    base/time_test.cpp
    base/utf_test.cpp
    base/utf16_offsets_test.cpp
    base/uuid_test.cpp
)
target_include_directories(dwso_base_tests PRIVATE "${CMAKE_CURRENT_SOURCE_DIR}")  # for support/
target_link_libraries(dwso_base_tests PRIVATE dwso_base dwso_test_process Catch2::Catch2WithMain)
# A program that a test expects to end with an error.
add_executable(dwso_thread_check_misuse support/thread_check_misuse.cpp)
target_link_libraries(dwso_thread_check_misuse PRIVATE dwso_base)
dwso_configure_target(dwso_thread_check_misuse)
target_compile_definitions(dwso_base_tests PRIVATE "DWSO_THREAD_CHECK_MISUSE=\"$<TARGET_FILE:dwso_thread_check_misuse>\"")
add_dependencies(dwso_base_tests dwso_thread_check_misuse)
dwso_configure_target(dwso_base_tests)
catch_discover_tests(dwso_base_tests ADD_TAGS_AS_LABELS)
# See the same setting in src/base.
set_source_files_properties(base/lowercase_test.cpp PROPERTIES COMPILE_OPTIONS "$<$<CONFIG:Debug>:-O2>")

add_executable(dwso_model_tests
    model/completion_log_test.cpp
    model/config_changes_test.cpp
    model/config_file_test.cpp
    model/config_keys_test.cpp
    model/config_test.cpp
    model/header_rules_test.cpp
    model/http_advice_test.cpp
    model/message_json_test.cpp
    model/naming_test.cpp
    model/pipe_name_test.cpp
    model/queue_file_test.cpp
    model/settings_test.cpp
    model/task_edit_test.cpp
    model/text_test.cpp
    model/url_test.cpp
)
target_compile_definitions(dwso_model_tests
    PRIVATE
        "DWSO_TEST_DATA_DIR=\"${CMAKE_CURRENT_SOURCE_DIR}/data\""
        "DWSO_EXAMPLES_DIR=\"${PROJECT_SOURCE_DIR}/examples\""
)
target_include_directories(dwso_model_tests PRIVATE "${CMAKE_CURRENT_SOURCE_DIR}")
target_link_libraries(dwso_model_tests PRIVATE dwso_model Catch2::Catch2WithMain)
dwso_configure_target(dwso_model_tests)
catch_discover_tests(dwso_model_tests)

add_executable(dwso_script_tests
    script/engine_test.cpp
    script/events_test.cpp
    script/examples_test.cpp
    script/files_test.cpp
    script/filter_test.cpp
    script/vm_test.cpp
)
target_compile_definitions(dwso_script_tests
    PRIVATE
        "DWSO_DOCS_DIR=\"${PROJECT_SOURCE_DIR}/docs\""
        "DWSO_EXAMPLES_DIR=\"${PROJECT_SOURCE_DIR}/examples\""
)
target_include_directories(dwso_script_tests PRIVATE "${CMAKE_CURRENT_SOURCE_DIR}")
target_link_libraries(dwso_script_tests PRIVATE dwso_script Catch2::Catch2WithMain)
dwso_configure_target(dwso_script_tests)
catch_discover_tests(dwso_script_tests)

add_executable(dwso_log_tests
    log/app_log_test.cpp
    log/log_reader_test.cpp
)
target_include_directories(dwso_log_tests PRIVATE "${CMAKE_CURRENT_SOURCE_DIR}")
target_link_libraries(dwso_log_tests PRIVATE dwso_log Catch2::Catch2WithMain)
dwso_configure_target(dwso_log_tests)
catch_discover_tests(dwso_log_tests)

add_executable(dwso_cli_tests
    cli/arguments_test.cpp
    cli/bridge_command_test.cpp
    cli/daemon_test.cpp
    cli/file_commands_test.cpp
    cli/hosted_engine_test.cpp
    cli/log_commands_test.cpp
    cli/report_json_test.cpp
    cli/report_test.cpp
    cli/route_test.cpp
    cli/script_commands_test.cpp
    cli/task_commands_test.cpp
)
target_compile_definitions(dwso_cli_tests PRIVATE "DWSO_VERSION=\"${PROJECT_VERSION}\"")
target_include_directories(dwso_cli_tests PRIVATE "${CMAKE_CURRENT_SOURCE_DIR}")
target_link_libraries(dwso_cli_tests PRIVATE dwso_cli Catch2::Catch2WithMain)
dwso_configure_target(dwso_cli_tests)
catch_discover_tests(dwso_cli_tests)

# What the tests of programs share.
add_library(dwso_test_process STATIC
    support/bridge_process.cpp
    support/dwso_process.cpp
    support/process.cpp
    support/pipe_server.cpp
)
target_include_directories(dwso_test_process PUBLIC "${CMAKE_CURRENT_SOURCE_DIR}")
target_compile_definitions(dwso_test_process PRIVATE "DWSO_TEST_BUILD_DIR=\"${CMAKE_BINARY_DIR}\"")
target_link_libraries(dwso_test_process PUBLIC WIL::WIL PRIVATE dwso_model)
dwso_configure_target(dwso_test_process)

# The HTTP server that the tests download from.
add_library(dwso_test_server STATIC support/test_server.cpp)
target_include_directories(dwso_test_server PUBLIC "${CMAKE_CURRENT_SOURCE_DIR}")
target_link_libraries(dwso_test_server PUBLIC dwso_base dwso_model asio::asio)
dwso_configure_target(dwso_test_server)

if(WIN32)
    add_executable(dwso_platform_tests
        platform/console_test.cpp
        platform/folders_test.cpp
        platform/pipe_client_test.cpp
        platform/pipe_owner_test.cpp
        platform/pipe_server_test.cpp
        platform/proxy_settings_test.cpp
        platform/terminal_test.cpp
        platform/writer_lock_test.cpp
    )
    target_link_libraries(dwso_platform_tests
        PRIVATE dwso_platform dwso_pipe_server dwso_test_process Catch2::Catch2WithMain
    )
    dwso_configure_target(dwso_platform_tests)
    catch_discover_tests(dwso_platform_tests)

    # The programs, run as processes.
    # Stands in for dwso.exe in the tests of dwsow.
    add_executable(dwso_record_arguments support/record_arguments.cpp)
    target_link_libraries(dwso_record_arguments PRIVATE dwso_platform)
    dwso_configure_target(dwso_record_arguments)

    # Sends Ctrl+C and Ctrl+Break to a daemon of the tests.
    add_executable(dwso_send_ctrl support/send_ctrl.cpp)
    target_link_libraries(dwso_send_ctrl PRIVATE WIL::WIL)
    dwso_configure_target(dwso_send_ctrl)

    add_executable(dwso_app_tests
        apps/bridge_test.cpp
        apps/daemon_test.cpp
        apps/launcher_test.cpp
        apps/program_test.cpp
        apps/writer_lock_test.cpp
    )
    target_compile_definitions(dwso_app_tests
        PRIVATE
            "DWSO_BRIDGE=\"$<TARGET_FILE:dwso_bridge>\""
            "DWSO_EXAMPLES_DIR=\"${PROJECT_SOURCE_DIR}/examples\""
            "DWSO_LAUNCHER=\"$<TARGET_FILE:dwsow>\""
            "DWSO_PROGRAM=\"$<TARGET_FILE:dwso>\""
            "DWSO_RECORD_ARGUMENTS=\"$<TARGET_FILE:dwso_record_arguments>\""
            "DWSO_SEND_CTRL=\"$<TARGET_FILE:dwso_send_ctrl>\""
            "DWSO_VERSION=\"${PROJECT_VERSION}\""
    )
    target_link_libraries(dwso_app_tests
        PRIVATE dwso_model dwso_platform dwso_test_process dwso_test_server Catch2::Catch2WithMain
    )
    add_dependencies(dwso_app_tests dwso dwso_bridge dwsow dwso_record_arguments dwso_send_ctrl)
    dwso_configure_target(dwso_app_tests)
    catch_discover_tests(dwso_app_tests PROPERTIES LABELS programs)
endif()

add_executable(dwso_test_child support/child.cpp)
target_link_libraries(dwso_test_child PRIVATE dwso_base)
dwso_configure_target(dwso_test_child)

add_executable(dwso_support_tests support/process_test.cpp)
target_compile_definitions(dwso_support_tests PRIVATE "DWSO_TEST_CHILD=\"$<TARGET_FILE:dwso_test_child>\"")
target_link_libraries(dwso_support_tests PRIVATE dwso_test_process dwso_base Catch2::Catch2WithMain)
add_dependencies(dwso_support_tests dwso_test_child)
dwso_configure_target(dwso_support_tests)
catch_discover_tests(dwso_support_tests PROPERTIES LABELS programs)

# The generator of the look headers, and the headers that the build made with it.
add_executable(dwso_look_tests
    look/css_test.cpp
    look/svg_test.cpp
)
target_link_libraries(dwso_look_tests PRIVATE dwso_look_generator dwso_ui Catch2::Catch2WithMain)
dwso_configure_target(dwso_look_tests)
catch_discover_tests(dwso_look_tests)

add_executable(dwso_contract_tests
    contract/notice_text_test.cpp
    contract/snapshot_test.cpp
    contract/translator_test.cpp
)
target_link_libraries(dwso_contract_tests PRIVATE dwso_contract tomlplusplus::tomlplusplus Catch2::Catch2WithMain)
dwso_configure_target(dwso_contract_tests)
catch_discover_tests(dwso_contract_tests)

add_executable(dwso_front_tests
    front/add_form_test.cpp
    front/delete_form_test.cpp
    front/edit_form_test.cpp
    front/queue_view_test.cpp
    front/selection_test.cpp
    front/task_facts_test.cpp
)
target_link_libraries(dwso_front_tests PRIVATE dwso_front Catch2::Catch2WithMain)
dwso_configure_target(dwso_front_tests)
catch_discover_tests(dwso_front_tests)

# The made-up data of the mock of the window.
add_library(dwso_mock_data STATIC support/mock_data.cpp)
target_include_directories(dwso_mock_data PUBLIC "${CMAKE_CURRENT_SOURCE_DIR}")
target_link_libraries(dwso_mock_data PUBLIC dwso_contract)
dwso_configure_target(dwso_mock_data)

add_executable(dwso_tui_tests
    tui/add_dialog_test.cpp
    tui/delete_dialog_test.cpp
    tui/details_test.cpp
    tui/edit_dialog_test.cpp
    tui/fit_test.cpp
    tui/help_test.cpp
    tui/input_test.cpp
    tui/keys_test.cpp
    tui/line_edit_test.cpp
    tui/loop_test.cpp
    tui/main_screen_test.cpp
    tui/menu_test.cpp
    tui/search_test.cpp
)
target_link_libraries(dwso_tui_tests PRIVATE dwso_tui dwso_mock_data Catch2::Catch2WithMain)
dwso_configure_target(dwso_tui_tests)
catch_discover_tests(dwso_tui_tests)

# A screen of text fields only.
add_library(dwso_fields_screen STATIC support/fields_screen.cpp)
target_include_directories(dwso_fields_screen PUBLIC "${CMAKE_CURRENT_SOURCE_DIR}")
target_link_libraries(dwso_fields_screen PUBLIC dwso_ui)
dwso_configure_target(dwso_fields_screen)

add_executable(dwso_ui_tests
    ui/add_dialog_test.cpp
    ui/bars_test.cpp
    ui/closing_test.cpp
    ui/command_test.cpp
    ui/delete_dialog_test.cpp
    ui/details_test.cpp
    ui/dialog_test.cpp
    ui/draft_test.cpp
    ui/edit_dialog_test.cpp
    ui/frame_test.cpp
    ui/info_dialog_test.cpp
    ui/keys_test.cpp
    ui/layout_test.cpp
    ui/list_test.cpp
    ui/log_test.cpp
    ui/look_test.cpp
    ui/main_window_test.cpp
    ui/menu_test.cpp
    ui/panel_test.cpp
    ui/parts_test.cpp
    ui/scroll_test.cpp
    ui/select_test.cpp
    ui/settings_dialog_test.cpp
    ui/settings_folders_test.cpp
    ui/settings_scripts_test.cpp
    ui/text_cache_test.cpp
    ui/text_field_test.cpp
    ui/toolbar_test.cpp
    ui/tree_test.cpp
)
target_link_libraries(dwso_ui_tests PRIVATE dwso_ui dwso_mock_data Catch2::Catch2WithMain)
dwso_configure_target(dwso_ui_tests)
catch_discover_tests(dwso_ui_tests)

add_executable(dwso_engine_tests
    engine/attempt_hooks_test.cpp
    engine/attempt_test.cpp
    engine/download_file_test.cpp
    engine/downloads_commands_test.cpp
    engine/downloads_hooks_test.cpp
    engine/downloads_test.cpp
    engine/engine_test.cpp
    engine/host_breaker_test.cpp
    engine/host_test.cpp
    engine/http_thread_test.cpp
    engine/part_plan_test.cpp
    engine/proxy_test.cpp
    engine/queue_test.cpp
    engine/requests_test.cpp
    engine/response_test.cpp
    engine/script_hooks_test.cpp
    engine/slots_test.cpp
    engine/store_test.cpp
    engine/test_server_test.cpp
    engine/worker_thread_test.cpp
)
target_include_directories(dwso_engine_tests PRIVATE "${CMAKE_CURRENT_SOURCE_DIR}")
target_link_libraries(dwso_engine_tests PRIVATE dwso_engine dwso_test_server CURL::libcurl Catch2::Catch2WithMain)
dwso_configure_target(dwso_engine_tests)
catch_discover_tests(dwso_engine_tests)

add_executable(dwso_session_tests
    session/controller_test.cpp
    session/publish_rule_test.cpp
    session/queue_operations_test.cpp
    session/settings_operations_test.cpp
    session/snapshot_builder_test.cpp
    session/url_source_test.cpp
)
target_include_directories(dwso_session_tests PRIVATE "${CMAKE_CURRENT_SOURCE_DIR}")
target_link_libraries(dwso_session_tests PRIVATE dwso_session dwso_test_server Catch2::Catch2WithMain)
dwso_configure_target(dwso_session_tests)
catch_discover_tests(dwso_session_tests)

# Libraries that no part of the program uses yet.
add_executable(dwso_library_tests
    libraries/ada_test.cpp
    libraries/argparse_test.cpp
    libraries/ftxui_test.cpp
    libraries/glaze_test.cpp
    libraries/quickjs_test.cpp
    libraries/re2_test.cpp
    libraries/spdlog_test.cpp
    libraries/tomlplusplus_test.cpp
)
target_link_libraries(dwso_library_tests
    PRIVATE
        ada::ada
        argparse::argparse
        ftxui::dom
        glaze::glaze
        qjs
        re2::re2
        spdlog::spdlog
        tomlplusplus::tomlplusplus
        Catch2::Catch2WithMain
)
dwso_configure_target(dwso_library_tests)
catch_discover_tests(dwso_library_tests)

if(WIN32)
    add_executable(dwso_shell_tests
        shell/clipboard_test.cpp
        shell/d2d_canvas_test.cpp
        shell/drop_data_test.cpp
        shell/drop_target_test.cpp
        shell/dwrite_text_test.cpp
        shell/icon_test.cpp
        shell/input_method_test.cpp
        shell/title_bar_test.cpp
        shell/tray_test.cpp
        shell/window_test.cpp
    )
    target_compile_definitions(dwso_shell_tests PRIVATE "DWSO_ICON_FILE=\"${PROJECT_SOURCE_DIR}/apps/dwso.ico\"")
    target_link_libraries(dwso_shell_tests PRIVATE dwso_shell dwso_fields_screen Catch2::Catch2WithMain)
    dwso_configure_target(dwso_shell_tests)
    catch_discover_tests(dwso_shell_tests)

    # A program of its own, so that the tests of the commands are not linked with what draws a window.
    add_executable(dwso_window_mode_tests cli/window_state_test.cpp)
    target_include_directories(dwso_window_mode_tests PRIVATE "${CMAKE_CURRENT_SOURCE_DIR}")
    target_link_libraries(dwso_window_mode_tests PRIVATE dwso_window_mode Catch2::Catch2WithMain)
    dwso_configure_target(dwso_window_mode_tests)
    catch_discover_tests(dwso_window_mode_tests)
endif()

# src/ui, src/front, src/tui and src/contract must stay free of system headers and of the engine, and src/front and
# src/tui of ui too. ninja knows which headers each of their objects was compiled from.
if(WIN32)
    set(check_includes ${CMAKE_COMMAND}
        -DNINJA=${CMAKE_MAKE_PROGRAM}
        -DBUILD_DIR=${CMAKE_BINARY_DIR}
        -DSOURCE_DIR=${PROJECT_SOURCE_DIR}
    )
    set(check_includes_script ${CMAKE_CURRENT_SOURCE_DIR}/ui/check_includes.cmake)
    add_test(NAME ui_includes_only_what_it_may
        COMMAND ${check_includes}
            "-DALLOWED=ui|front|contract|model|base"
            "-DOBJECTS=$<TARGET_OBJECTS:dwso_ui>;$<TARGET_OBJECTS:dwso_contract>"
            -P ${check_includes_script}
    )
    add_test(NAME front_includes_only_what_it_may
        COMMAND ${check_includes}
            "-DALLOWED=front|contract|model|base"
            "-DOBJECTS=$<TARGET_OBJECTS:dwso_front>"
            -P ${check_includes_script}
    )
    add_test(NAME tui_includes_only_what_it_may
        COMMAND ${check_includes}
            "-DALLOWED=tui|front|contract|model|base"
            "-DOBJECTS=$<TARGET_OBJECTS:dwso_tui>"
            -P ${check_includes_script}
    )
endif()
