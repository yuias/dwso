add_library(dwso_base STATIC
    error.cpp
    lowercase.cpp
    paths.cpp
    time.cpp
    utf.cpp
    utf16_offsets.cpp
    uuid.cpp
    windows/file.cpp
    windows/local_time.cpp
    windows/thread.cpp
)
target_include_directories(dwso_base PUBLIC "${PROJECT_SOURCE_DIR}/src")
dwso_configure_target(dwso_base)
# Unoptimized, the test that calls toLowercase for every character takes several seconds.
set_source_files_properties(lowercase.cpp utf.cpp PROPERTIES COMPILE_OPTIONS "$<$<CONFIG:Debug>:-O2>")
