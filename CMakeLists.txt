cmake_minimum_required(VERSION 4.2)
project(dwso VERSION 0.3.1 LANGUAGES C CXX)
if(WIN32)
    # Named here so that the resources of the programs do not depend on a library having enabled it.
    enable_language(RC)
endif()

option(DWSO_ASAN "Build with AddressSanitizer" OFF)

set(CMAKE_CXX_STANDARD 26)
set(CMAKE_CXX_STANDARD_REQUIRED ON)
set(CMAKE_CXX_EXTENSIONS OFF)
# Without modules the scan only adds response files to the compile commands, which clang-tidy cannot read
# before the first build.
set(CMAKE_CXX_SCAN_FOR_MODULES OFF)
set(CMAKE_RUNTIME_OUTPUT_DIRECTORY "${CMAKE_BINARY_DIR}/bin")

# These apply to the libraries as well: every object in a program must agree on the C runtime, on the
# hardening of the standard library and on the sanitizer.
set(CMAKE_MSVC_RUNTIME_LIBRARY "MultiThreaded$<$<CONFIG:Debug>:Debug>")
if(WIN32)
    add_compile_definitions(_MSVC_STL_HARDENING=1)
endif()
if(DWSO_ASAN)
    # Not for the resource compiler, which does not know these options.
    add_compile_options("$<$<COMPILE_LANGUAGE:C,CXX>:-fsanitize=address;-fno-omit-frame-pointer>")
    add_link_options(-fsanitize=address)
endif()

# __FILE__ and std::source_location give paths relative to the repository, also in the libraries.
add_compile_options("$<$<COMPILE_LANGUAGE:C,CXX>:-fmacro-prefix-map=${PROJECT_SOURCE_DIR}/=>")

include(cmake/dependencies.cmake)
include(cmake/targets.cmake)

enable_testing()
add_subdirectory(tools/generate_look)
add_subdirectory(src)
add_subdirectory(tests)
if(WIN32)
    include(cmake/small_programs.cmake)
    add_subdirectory(apps/dwso)
    add_subdirectory(apps/dwso-bridge)
    add_subdirectory(apps/dwsow)
    add_subdirectory(apps/ui_trial)
endif()
