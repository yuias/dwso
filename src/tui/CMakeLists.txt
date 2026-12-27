# The terminal interface. Nothing here reads the console or a file, or knows Windows.
add_library(dwso_tui STATIC
    fit.cpp
    input.cpp
    keys.cpp
    line_edit.cpp
)
target_link_libraries(dwso_tui
    PUBLIC dwso_base dwso_contract
    PRIVATE ftxui::screen
)
dwso_configure_target(dwso_tui)
