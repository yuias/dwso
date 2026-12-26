# Libraries are fetched by commit, not by tag, because a tag can be moved.
include(FetchContent)

FetchContent_Declare(Catch2
    GIT_REPOSITORY https://github.com/catchorg/Catch2.git
    GIT_TAG 08092139210881f01a34e60c5f2fd6afa0ea4024  # v3.16.1
    SYSTEM
)
FetchContent_MakeAvailable(Catch2)
list(APPEND CMAKE_MODULE_PATH "${catch2_SOURCE_DIR}/extras")

if(WIN32)
    set(WIL_BUILD_TESTS OFF)
    set(WIL_BUILD_PACKAGING OFF)
    FetchContent_Declare(wil
        GIT_REPOSITORY https://github.com/microsoft/wil.git
        GIT_TAG cbf677fb0a942557d08fd129f4c106a76247b2ec  # v1.0.260126.7
        SYSTEM
    )
    FetchContent_MakeAvailable(wil)
endif()

# Asio's repository has no CMake project, so the target is defined here.
FetchContent_Declare(asio
    GIT_REPOSITORY https://github.com/chriskohlhoff/asio.git
    GIT_TAG b06b5eaf695e255bf3e3807a5596118615c76da6  # 1.40.0
    SYSTEM
)
FetchContent_MakeAvailable(asio)
add_library(asio INTERFACE)
add_library(asio::asio ALIAS asio)
target_include_directories(asio SYSTEM INTERFACE "${asio_SOURCE_DIR}/include")
target_compile_definitions(asio INTERFACE ASIO_STANDALONE)
if(WIN32)
    # Without a target version Asio warns and assumes Windows 7.
    target_compile_definitions(asio INTERFACE _WIN32_WINNT=0x0A00 WIN32_LEAN_AND_MEAN)
    target_link_libraries(asio INTERFACE ws2_32 mswsock)
else()
    find_package(Threads REQUIRED)
    target_link_libraries(asio INTERFACE Threads::Threads)
endif()
