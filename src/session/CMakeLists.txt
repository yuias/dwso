# What runs between a window and the engine. It belongs to the engine thread.
add_library(dwso_session STATIC
    controller.cpp
    publish_rule.cpp
    queue_operations.cpp
    settings_operations.cpp
    snapshot_builder.cpp
    url_source.cpp
)
target_link_libraries(dwso_session PUBLIC dwso_contract dwso_engine dwso_log)
dwso_configure_target(dwso_session)
