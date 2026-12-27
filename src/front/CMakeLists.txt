# The rules that the front ends share. Nothing here draws, waits, reads a file or knows Windows.
add_library(dwso_front STATIC
    add_form.cpp
    command.cpp
    delete_form.cpp
    edit_form.cpp
    queue_view.cpp
    selection.cpp
    task_facts.cpp
)
target_link_libraries(dwso_front PUBLIC dwso_base dwso_contract)
dwso_configure_target(dwso_front)
