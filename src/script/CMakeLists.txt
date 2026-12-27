add_library(dwso_script STATIC
    events.cpp
)
target_include_directories(dwso_script PUBLIC "${PROJECT_SOURCE_DIR}/src")
target_link_libraries(dwso_script PUBLIC dwso_model PRIVATE glaze::glaze)
dwso_configure_target(dwso_script)
