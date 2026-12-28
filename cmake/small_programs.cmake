# dwso_client is what dwsow and dwso-bridge are linked with: dwso_platform and what it needs. In a release it is a copy
# that is compiled for size, together with those programs, while dwso.exe stays compiled for speed.
if(NOT CMAKE_BUILD_TYPE STREQUAL "Release")
    add_library(dwso_client INTERFACE)
    target_link_libraries(dwso_client INTERFACE dwso_platform)
    return()
endif()

set(client_sources "")
foreach(library dwso_base dwso_model dwso_platform)
    get_target_property(directory ${library} SOURCE_DIR)
    get_target_property(sources ${library} SOURCES)
    list(TRANSFORM sources PREPEND "${directory}/")
    list(APPEND client_sources ${sources})
endforeach()
add_library(dwso_client STATIC ${client_sources})
target_include_directories(dwso_client PUBLIC "${PROJECT_SOURCE_DIR}/src")
target_link_libraries(dwso_client
    PUBLIC WIL::WIL advapi32 ole32 shell32
    PRIVATE ada::ada glaze::glaze tomlplusplus::tomlplusplus icu
)
dwso_configure_target(dwso_client)
target_compile_options(dwso_client PUBLIC "$<$<COMPILE_LANGUAGE:C,CXX>:-Os;-flto>")
# The universal C runtime is a part of Windows since Windows 10. The rest of the C runtime is not, and stays static.
target_link_options(dwso_client PUBLIC -flto LINKER:/NODEFAULTLIB:libucrt.lib LINKER:/DEFAULTLIB:ucrt.lib)
