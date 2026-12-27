# The program of the build that writes the headers of the look from design/mock. The parsing is a library, which the
# tests call.
add_library(dwso_look_generator STATIC
    css.cpp
    svg.cpp
)
target_include_directories(dwso_look_generator PUBLIC "${CMAKE_CURRENT_SOURCE_DIR}" "${PROJECT_SOURCE_DIR}/src")
dwso_configure_target(dwso_look_generator)

add_executable(generate_look main.cpp)
target_link_libraries(generate_look PRIVATE dwso_look_generator)
dwso_configure_target(generate_look)
