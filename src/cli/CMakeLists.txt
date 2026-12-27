add_library(dwso_cli STATIC
    arguments.cpp
)
# dwso_base is here for the include directory of src.
target_link_libraries(dwso_cli
    PUBLIC dwso_base
    PRIVATE argparse::argparse
)
# The text of --version.
target_compile_definitions(dwso_cli PRIVATE "DWSO_VERSION=\"${PROJECT_VERSION}\"")
dwso_configure_target(dwso_cli)
