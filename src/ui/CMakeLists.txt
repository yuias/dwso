add_library(dwso_ui STATIC text_field.cpp)
target_link_libraries(dwso_ui PUBLIC dwso_base)
dwso_configure_target(dwso_ui)
