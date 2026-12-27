# The terminal interface. Nothing here reads the console or a file, or knows Windows.
add_library(dwso_tui STATIC
    keys.cpp
)
target_link_libraries(dwso_tui PUBLIC dwso_base dwso_contract)
dwso_configure_target(dwso_tui)
