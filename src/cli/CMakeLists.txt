add_library(dwso_cli STATIC
    arguments.cpp
    report.cpp
    report_json.cpp
)
target_link_libraries(dwso_cli
    PUBLIC dwso_model
    PRIVATE argparse::argparse glaze::glaze
)
# The text of --version.
target_compile_definitions(dwso_cli PRIVATE "DWSO_VERSION=\"${PROJECT_VERSION}\"")
dwso_configure_target(dwso_cli)
