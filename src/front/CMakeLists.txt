# The rules that the front ends share. Nothing here draws, waits, reads a file or knows Windows.
add_library(dwso_front STATIC
    command.cpp
    queue_view.cpp
    selection.cpp
)
target_link_libraries(dwso_front PUBLIC dwso_base dwso_contract)
dwso_configure_target(dwso_front)
