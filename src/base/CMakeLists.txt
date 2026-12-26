add_library(dwso_base STATIC error.cpp file.cpp time.cpp utf.cpp utf16_offsets.cpp uuid.cpp)
target_include_directories(dwso_base PUBLIC "${PROJECT_SOURCE_DIR}/src")
dwso_configure_target(dwso_base)
