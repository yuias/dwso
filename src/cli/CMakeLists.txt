add_library(dwso_cli STATIC
    arguments.cpp
    report.cpp
    report_json.cpp
)
target_link_libraries(dwso_cli
    PUBLIC dwso_model
    PRIVATE dwso_engine argparse::argparse glaze::glaze
)
# The text of --version: the version of this project and the commit that was built.
target_compile_definitions(dwso_cli PRIVATE "DWSO_VERSION=\"${PROJECT_VERSION}\"")
set(git_hash_header "${CMAKE_BINARY_DIR}/generated/git_hash.h")
add_custom_target(dwso_git_hash
    COMMAND ${CMAKE_COMMAND} "-DSOURCE_DIR=${PROJECT_SOURCE_DIR}" "-DOUTPUT=${git_hash_header}"
        -P "${PROJECT_SOURCE_DIR}/cmake/git_hash.cmake"
    BYPRODUCTS "${git_hash_header}"
    VERBATIM
)
add_dependencies(dwso_cli dwso_git_hash)
target_include_directories(dwso_cli PRIVATE "${CMAKE_BINARY_DIR}/generated")
dwso_configure_target(dwso_cli)
