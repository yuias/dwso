add_library(dwso_cli STATIC
    arguments.cpp
    bridge_command.cpp
    daemon.cpp
    engine_access.cpp
    file_commands.cpp
    hosted_engine.cpp
    log_commands.cpp
    report.cpp
    report_json.cpp
    route.cpp
    script_commands.cpp
    task_commands.cpp
)
target_link_libraries(dwso_cli
    PUBLIC dwso_engine dwso_log dwso_model dwso_pipe_server
    PRIVATE argparse::argparse glaze::glaze WIL::WIL
)
# The text of --version: the version of this project and the commit that was built.
target_compile_definitions(dwso_cli PRIVATE "DWSO_VERSION=\"${PROJECT_VERSION}\"")
set(git_hash_header "${CMAKE_BINARY_DIR}/generated/git_hash.h")
add_custom_target(dwso_git_hash
    COMMAND ${CMAKE_COMMAND} "-DSOURCE_DIR=${PROJECT_SOURCE_DIR}" "-DOUTPUT=${git_hash_header}"
        -P "${PROJECT_SOURCE_DIR}/cmake/git_hash.cmake"
    BYPRODUCTS "${git_hash_header}"
    VERBATIM
)
add_dependencies(dwso_cli dwso_git_hash)
target_include_directories(dwso_cli PRIVATE "${CMAKE_BINARY_DIR}/generated")
dwso_configure_target(dwso_cli)

# What the window and the terminal interface share. Libraries of their own, so that the commands and their tests are
# linked neither with the session nor with what draws.
add_library(dwso_front_end STATIC front_end.cpp frame_limit.cpp)
target_link_libraries(dwso_front_end PUBLIC dwso_cli dwso_front dwso_session PRIVATE dwso_platform)
dwso_configure_target(dwso_front_end)

add_library(dwso_window_mode STATIC window_mode.cpp window_state.cpp)
target_link_libraries(dwso_window_mode PUBLIC dwso_front_end dwso_ui PRIVATE dwso_shell glaze::glaze WIL::WIL)
dwso_configure_target(dwso_window_mode)

add_library(dwso_tui_mode STATIC tui_mode.cpp)
target_link_libraries(dwso_tui_mode PUBLIC dwso_front_end PRIVATE dwso_platform dwso_shell dwso_tui WIL::WIL)
dwso_configure_target(dwso_tui_mode)
