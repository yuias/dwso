add_library(dwso_base STATIC utf.cpp)
target_include_directories(dwso_base PUBLIC "${PROJECT_SOURCE_DIR}/src")
dwso_configure_target(dwso_base)
