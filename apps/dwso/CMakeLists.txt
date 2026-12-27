# The manifest keeps Windows from opening a console window for a start from a shortcut.
add_executable(dwso main.cpp dwso.manifest)
target_link_libraries(dwso PRIVATE dwso_cli dwso_log dwso_platform WIL::WIL)
dwso_configure_target(dwso)
