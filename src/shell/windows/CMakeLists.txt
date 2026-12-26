add_library(dwso_shell STATIC dwrite_text.cpp)
target_link_libraries(dwso_shell PUBLIC dwso_ui WIL::WIL dwrite icu)
dwso_configure_target(dwso_shell)
