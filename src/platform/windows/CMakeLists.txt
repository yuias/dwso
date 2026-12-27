add_library(dwso_platform STATIC folders.cpp pipe_client.cpp pipe_owner.cpp proxy_settings.cpp)
target_link_libraries(dwso_platform PUBLIC dwso_model WIL::WIL advapi32 ole32 shell32)
dwso_configure_target(dwso_platform)
