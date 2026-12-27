# What a front end and the core say to each other. Nothing here waits, reads a file or knows Windows.
add_library(dwso_contract STATIC
    event.cpp
    intent.cpp
    notice.cpp
    notice_text.cpp
    snapshot.cpp
    translator.cpp
)
target_link_libraries(dwso_contract
    PUBLIC dwso_model
    PRIVATE tomlplusplus::tomlplusplus
)
dwso_configure_target(dwso_contract)
