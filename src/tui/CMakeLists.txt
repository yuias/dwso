# The terminal interface. Nothing here reads the console or a file, or knows Windows.
add_library(dwso_tui STATIC
    dialogs/add.cpp
    dialogs/delete.cpp
    dialogs/dialog.cpp
    dialogs/edit.cpp
    fit.cpp
    input.cpp
    keys.cpp
    line_edit.cpp
    look.cpp
    loop.cpp
    picker.cpp
    tui_screen.cpp
    view/details.cpp
    view/help.cpp
    view/list.cpp
    view/menu.cpp
    view/parts.cpp
    view/status.cpp
    view/tree.cpp
)
target_link_libraries(dwso_tui PUBLIC dwso_base dwso_contract dwso_front ftxui::dom ftxui::screen)
dwso_configure_target(dwso_tui)
