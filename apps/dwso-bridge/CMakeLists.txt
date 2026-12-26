add_executable(dwso_bridge main.cpp)
set_target_properties(dwso_bridge PROPERTIES OUTPUT_NAME dwso-bridge)
target_link_libraries(dwso_bridge PRIVATE dwso_platform glaze::glaze)
dwso_configure_target(dwso_bridge)
