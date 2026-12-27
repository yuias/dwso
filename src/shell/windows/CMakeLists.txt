add_library(dwso_shell STATIC
    clipboard.cpp
    d2d_canvas.cpp
    drop_data.cpp
    drop_target.cpp
    dwrite_text.cpp
    icon.cpp
    input_method.cpp
    system_look.cpp
    title_bar.cpp
    tray.cpp
    window.cpp
)
target_link_libraries(dwso_shell
    PUBLIC dwso_ui WIL::WIL advapi32 d2d1 d3d11 dwmapi dwrite dxgi gdi32 icu imm32 ole32 shell32 windowscodecs
)
dwso_configure_target(dwso_shell)
