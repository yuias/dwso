add_library(dwso_engine STATIC
    attempt.cpp
    download_file.cpp
    downloads.cpp
    downloads_commands.cpp
    engine.cpp
    host.cpp
    host_breaker.cpp
    http_thread.cpp
    part_plan.cpp
    proxy.cpp
    queue.cpp
    requests.cpp
    response.cpp
    script_hooks.cpp
    slots.cpp
    store.cpp
    url.cpp
)
target_include_directories(dwso_engine PUBLIC "${PROJECT_SOURCE_DIR}/src")
target_link_libraries(dwso_engine PUBLIC dwso_model dwso_script asio::asio PRIVATE ada::ada CURL::libcurl)
dwso_configure_target(dwso_engine)
