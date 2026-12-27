add_library(dwso_log STATIC
    app_log.cpp
    log_reader.cpp
)
target_link_libraries(dwso_log
    PUBLIC dwso_base
    PRIVATE spdlog::spdlog glaze::glaze
)
dwso_configure_target(dwso_log)
