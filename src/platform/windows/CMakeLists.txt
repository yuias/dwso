add_library(dwso_platform STATIC console.cpp folders.cpp pipe_client.cpp pipe_owner.cpp proxy_settings.cpp registry.cpp terminal.cpp writer_lock.cpp)
target_link_libraries(dwso_platform PUBLIC dwso_model WIL::WIL advapi32 ole32 shell32)
dwso_configure_target(dwso_platform)

# A library of its own, so that the programs that are only clients do not get Asio.
add_library(dwso_pipe_server STATIC pipe_server.cpp)
target_link_libraries(dwso_pipe_server PUBLIC dwso_platform dwso_log asio::asio WIL::WIL)
dwso_configure_target(dwso_pipe_server)
