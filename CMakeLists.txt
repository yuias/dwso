cmake_minimum_required(VERSION 4.2)
project(dwso VERSION 0.1.0 LANGUAGES C CXX)

option(DWSO_ASAN "Build with AddressSanitizer" OFF)
option(DWSO_TSAN "Build with ThreadSanitizer" OFF)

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
    add_compile_options(-fsanitize=address -fno-omit-frame-pointer)
    add_link_options(-fsanitize=address)
endif()
if(DWSO_TSAN)
    add_compile_options(-fsanitize=thread -fno-omit-frame-pointer)
    add_link_options(-fsanitize=thread)
endif()

include(cmake/dependencies.cmake)
include(cmake/targets.cmake)

enable_testing()
add_subdirectory(src)
add_subdirectory(tests)
if(WIN32)
    add_subdirectory(apps/ui_trial)
endif()
