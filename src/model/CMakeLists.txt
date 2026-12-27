add_library(dwso_model STATIC
    completion_log.cpp
    config.cpp
    config_changes.cpp
    config_file.cpp
    config_keys.cpp
    header_rules.cpp
    http_advice.cpp
    message_json.cpp
    naming.cpp
    pipe_name.cpp
    queue_file.cpp
    settings.cpp
    task_edit.cpp
    text.cpp
    url.cpp
)
# The libraries are private, so that a header of model which includes one of them does not compile for a user of
# model, and the types stay usable without them.
target_link_libraries(dwso_model
    PUBLIC dwso_base
    PRIVATE ada::ada glaze::glaze tomlplusplus::tomlplusplus
)
dwso_configure_target(dwso_model)
