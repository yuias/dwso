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
