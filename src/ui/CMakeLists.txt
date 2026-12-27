# Made during the build, so that they cannot be older than the mock that they come from.
set(look_tokens "${CMAKE_BINARY_DIR}/generated/ui/look_tokens.h")
set(look_icons "${CMAKE_BINARY_DIR}/generated/ui/look_icons.h")
set(mock_dir "${PROJECT_SOURCE_DIR}/design/mock")
add_custom_command(
    OUTPUT "${look_tokens}" "${look_icons}"
    COMMAND generate_look "${mock_dir}/tokens.css" "${mock_dir}/gallery.html" "${CMAKE_BINARY_DIR}/generated/ui"
    DEPENDS generate_look "${mock_dir}/tokens.css" "${mock_dir}/gallery.html"
    COMMENT "Generating the headers of the look"
    VERBATIM
)

add_library(dwso_ui STATIC
    closing.cpp
    command.cpp
    dialog.cpp
    dialogs/add.cpp
    dialogs/delete.cpp
    dialogs/edit.cpp
    dialogs/info.cpp
    dialogs/quit.cpp
    frame.cpp
    keys.cpp
    layout.cpp
    look.cpp
    main_window.cpp
    panel.cpp
    parts.cpp
    scroll.cpp
    selection.cpp
    settings/draft.cpp
    settings/folders.cpp
    settings/form.cpp
    settings/settings_dialog.cpp
    text_cache.cpp
    text_field.cpp
    view_state.cpp
    view/bars.cpp
    view/details.cpp
    view/list.cpp
    view/log.cpp
    view/menu.cpp
    view/title.cpp
    view/toolbar.cpp
    view/tree.cpp
    "${look_tokens}"
    "${look_icons}"
)
target_include_directories(dwso_ui PUBLIC "${CMAKE_BINARY_DIR}/generated")
target_link_libraries(dwso_ui PUBLIC dwso_base dwso_contract)
dwso_configure_target(dwso_ui)
