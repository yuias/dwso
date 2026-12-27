# The manifest keeps Windows from opening a console window for a start from a shortcut.
add_executable(dwso main.cpp dwso.manifest)
target_link_libraries(dwso PRIVATE dwso_cli dwso_window_mode dwso_tui_mode dwso_log dwso_platform WIL::WIL delayimp)
# Only the window and the terminal interface need these, so they are loaded when first called: the commands and the
# daemon start without them.
foreach(dll IN ITEMS d2d1 d3d11 dwmapi dwrite gdi32 icu imm32 user32)
    target_link_options(dwso PRIVATE "LINKER:/DELAYLOAD:${dll}.dll")
endforeach()
dwso_configure_target(dwso)
dwso_add_resources(dwso dwso)
