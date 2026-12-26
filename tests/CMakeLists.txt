include(Catch)

add_executable(dwso_base_tests base/utf_test.cpp)
target_link_libraries(dwso_base_tests PRIVATE dwso_base Catch2::Catch2WithMain)
dwso_configure_target(dwso_base_tests)
catch_discover_tests(dwso_base_tests)
