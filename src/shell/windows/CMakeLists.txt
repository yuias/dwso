add_library(dwso_shell STATIC d2d_canvas.cpp dwrite_text.cpp input_method.cpp window.cpp)
target_link_libraries(dwso_shell PUBLIC dwso_ui WIL::WIL d2d1 d3d11 dwrite dxgi icu imm32 windowscodecs)
dwso_configure_target(dwso_shell)
