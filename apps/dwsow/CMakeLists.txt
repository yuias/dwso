# WIN32: a program of the window subsystem, which gets no console and for which a shell does not wait.
add_executable(dwsow WIN32 main.cpp)
target_link_libraries(dwsow PRIVATE dwso_platform)
dwso_configure_target(dwsow)
dwso_add_resources(dwsow "dwso launcher")
