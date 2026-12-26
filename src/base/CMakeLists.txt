add_library(dwso_base STATIC utf.cpp utf16_offsets.cpp)
target_include_directories(dwso_base PUBLIC "${PROJECT_SOURCE_DIR}/src")
dwso_configure_target(dwso_base)
