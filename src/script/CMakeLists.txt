add_library(dwso_script STATIC
    engine.cpp
    events.cpp
    files.cpp
    filter.cpp
    vm.cpp
)
target_include_directories(dwso_script PUBLIC "${PROJECT_SOURCE_DIR}/src")
target_link_libraries(dwso_script PUBLIC dwso_model PRIVATE glaze::glaze re2::re2 qjs)
dwso_configure_target(dwso_script)
