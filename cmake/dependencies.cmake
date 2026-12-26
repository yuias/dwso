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

# The compression and HTTP/2 libraries of curl come before it, because curl looks for them while it is configured.
# OVERRIDE_FIND_PACKAGE makes curl's find_package(ZLIB) take this build and not an installed one.
block()
    set(ZLIB_BUILD_SHARED OFF)
    set(ZLIB_BUILD_TESTING OFF)
    set(ZLIB_INSTALL OFF)
    FetchContent_Declare(ZLIB
        GIT_REPOSITORY https://github.com/madler/zlib.git
        GIT_TAG 99623ef7097352da7993ba614161fd6a311e046e  # v1.4
        SYSTEM
        EXCLUDE_FROM_ALL
        OVERRIDE_FIND_PACKAGE
    )
    FetchContent_MakeAvailable(ZLIB)
    add_library(ZLIB::ZLIB ALIAS zlibstatic)  # zlib gives this name to its shared library only
endblock()

block(PROPAGATE brotli_SOURCE_DIR)
    set(CMAKE_POLICY_DEFAULT_CMP0126 NEW)  # for set(CACHE) in brotli; see the note at curl
    set(BUILD_SHARED_LIBS OFF)
    set(BROTLI_BUILD_TOOLS OFF)
    FetchContent_Declare(brotli
        GIT_REPOSITORY https://github.com/google/brotli.git
        GIT_TAG db24a98aed38a16de78cc05ca15cdd8dc2a0d92d  # v1.2.1
        SYSTEM
        EXCLUDE_FROM_ALL
    )
    FetchContent_MakeAvailable(brotli)
endblock()

block(PROPAGATE nghttp2_SOURCE_DIR)
    # nghttp2 asks for CMake 3.14, by whose behavior the C runtime chosen for this project is ignored.
    set(CMAKE_POLICY_DEFAULT_CMP0091 NEW)
    set(CMAKE_POLICY_DEFAULT_CMP0126 NEW)  # for set(CACHE) in nghttp2; see the note at curl
    set(ENABLE_LIB_ONLY ON)
    set(ENABLE_DOC OFF)
    set(BUILD_TESTING OFF)
    set(BUILD_SHARED_LIBS OFF)
    set(BUILD_STATIC_LIBS ON)
    FetchContent_Declare(nghttp2
        GIT_REPOSITORY https://github.com/nghttp2/nghttp2.git
        GIT_TAG f3ba7e87e1c7fa901030199c88bb519ce8f56151  # v1.72.0
        GIT_SUBMODULES ""  # only the programs and tests of nghttp2 use them
        SYSTEM
        EXCLUDE_FROM_ALL
    )
    FetchContent_MakeAvailable(nghttp2)
endblock()

# curl takes its settings from variables. block() keeps them away from the rest of the project.
block()
    # curl declares some settings with set(CACHE), which by the old behavior of this policy discards the value set
    # here when the build directory is new. Libraries on the build machine would then be linked in.
    set(CMAKE_POLICY_DEFAULT_CMP0126 NEW)
    set(BUILD_SHARED_LIBS OFF)
    set(BUILD_CURL_EXE OFF)
    set(BUILD_TESTING OFF)
    set(BUILD_EXAMPLES OFF)
    set(BUILD_LIBCURL_DOCS OFF)
    set(BUILD_MISC_DOCS OFF)
    set(ENABLE_CURL_MANUAL OFF)
    set(CURL_DISABLE_INSTALL ON)
    set(CURL_ENABLE_EXPORT_TARGET OFF)
    set(PICKY_COMPILER OFF)  # extra warnings meant for the developers of curl
    # Nothing that happens to be installed on the build machine may be linked in.
    set(CURL_USE_PKGCONFIG OFF)
    set(CURL_USE_CMAKECONFIG OFF)
    set(CURL_ZLIB ON)
    set(CURL_BROTLI ON)
    # curl's find module for brotli only takes paths and names. These names are the targets built above.
    set(BROTLI_INCLUDE_DIR "${brotli_SOURCE_DIR}/c/include")
    set(BROTLIDEC_LIBRARY brotlidec)
    set(BROTLICOMMON_LIBRARY brotlicommon)
    set(CURL_ZSTD OFF)
    set(USE_NGHTTP2 ON)
    set(NGHTTP2_INCLUDE_DIR "${nghttp2_SOURCE_DIR}/lib/includes")  # found by name, like brotli
    set(NGHTTP2_LIBRARY nghttp2_static)
    set(USE_LIBIDN2 OFF)
    set(CURL_USE_LIBPSL OFF)
    set(CURL_USE_LIBSSH2 OFF)
    # TLS comes from Windows. Other systems are built without it for now.
    if(WIN32)
        set(CURL_USE_SCHANNEL ON)
    else()
        set(CURL_ENABLE_SSL OFF)
    endif()
    # Only HTTP and HTTPS are needed. curl 8.23 removed HTTP_ONLY, so each protocol is named.
    foreach(protocol DICT FILE FTP GOPHER IMAP IPFS LDAP MQTT POP3 RTSP SMTP TELNET TFTP WEBSOCKETS)
        set(CURL_DISABLE_${protocol} ON)
    endforeach()
    FetchContent_Declare(curl
        GIT_REPOSITORY https://github.com/curl/curl.git
        GIT_TAG e84766b621302deca6061aa5687a24e73bfaabbe  # curl-8_24_0
        SYSTEM
        EXCLUDE_FROM_ALL
    )
    FetchContent_MakeAvailable(curl)
endblock()

# Abseil, which RE2 is built on. Its repository is large, so the files of one commit are downloaded as an archive, and
# the hash pins what is in it.
block()
    set(ABSL_MSVC_STATIC_RUNTIME ON)  # Abseil sets the C runtime itself, to the DLL one unless told otherwise
    set(BUILD_TESTING OFF)  # Abseil includes CTest, which would turn testing on
    FetchContent_Declare(abseil
        URL https://github.com/abseil/abseil-cpp/archive/2065f4ded0558c6f89fee67c8e5228feb4eb960e.tar.gz  # 20260817.0
        URL_HASH SHA256=7f4240fe135c0b0dcdd2efa664f1393b1da7e25031e17560515f452182aa0c5e
        SYSTEM
        EXCLUDE_FROM_ALL
    )
    FetchContent_MakeAvailable(abseil)
endblock()

# RE2 takes the Abseil targets declared above.
block()
    set(RE2_INSTALL OFF)
    set(BUILD_SHARED_LIBS OFF)
    set(BUILD_TESTING OFF)  # RE2 includes CTest too
    FetchContent_Declare(re2
        GIT_REPOSITORY https://github.com/google/re2.git
        GIT_TAG bacc11854a14cb9dc628f95a489c611a15268431  # 2026-12-08
        SYSTEM
        EXCLUDE_FROM_ALL
    )
    FetchContent_MakeAvailable(re2)
endblock()

block()
    set(BUILD_SHARED_LIBS OFF)
    set(BUILD_TESTING OFF)  # Ada includes CTest too
    FetchContent_Declare(ada
        GIT_REPOSITORY https://github.com/ada-url/ada.git
        GIT_TAG 75f282df6bdc87dcb8c1e0b25065915cbe1b4a28  # v4.1.1
        SYSTEM
        EXCLUDE_FROM_ALL
    )
    FetchContent_MakeAvailable(ada)
endblock()

block()
    set(SPDLOG_USE_STD_FORMAT ON)  # messages are formatted by the standard library, not by the copy of fmt in spdlog
    set(BUILD_SHARED_LIBS OFF)
    FetchContent_Declare(spdlog
        URL https://github.com/gabime/spdlog/archive/79524ddd08a4ec981b7fea76afd08ee05f83755d.tar.gz  # v1.17.0
        URL_HASH SHA256=c6dee844e35a54cc80e3ab76aae2310763e0b49c7397549dfa4d4657d9737138
        SYSTEM
        EXCLUDE_FROM_ALL
    )
    FetchContent_MakeAvailable(spdlog)
endblock()

FetchContent_Declare(glaze
    URL https://github.com/stephenberry/glaze/archive/43b175e7446862b84ed07b2e5f5138433777680e.tar.gz  # v9.1.0
    URL_HASH SHA256=3216baf5b14874a3a833216f5d1a6e55c6eb09c70fc453c012a6b0217de06682
    SYSTEM
    EXCLUDE_FROM_ALL
)
FetchContent_MakeAvailable(glaze)
# glaze turns a warning off in everything that links it. Its headers are system headers, so nothing needs that.
set_property(TARGET glaze_glaze PROPERTY INTERFACE_COMPILE_OPTIONS "")

FetchContent_Declare(tomlplusplus
    URL https://github.com/marzer/tomlplusplus/archive/2a9b0e63044640a395b332620f55a31b0468c055.tar.gz  # v3.5.2
    URL_HASH SHA256=751756bcf5279597cd8dcf648c0982d8c20021a04860d6cf337a651525b7722a
    SYSTEM
    EXCLUDE_FROM_ALL
)
FetchContent_MakeAvailable(tomlplusplus)

FetchContent_Declare(argparse
    GIT_REPOSITORY https://github.com/p-ranav/argparse.git
    GIT_TAG 3eda91b2e1ce7d569f84ba295507c4cd8fd96910  # v3.2
    SYSTEM
    EXCLUDE_FROM_ALL
)
FetchContent_MakeAvailable(argparse)

block()
    # QuickJS-ng asks for CMake 3.10, by whose behavior the C runtime chosen for this project is ignored and option()
    # discards a value set here.
    set(CMAKE_POLICY_DEFAULT_CMP0091 NEW)
    set(CMAKE_POLICY_DEFAULT_CMP0077 NEW)
    set(QJS_ENABLE_INSTALL OFF)
    set(BUILD_SHARED_LIBS OFF)
    FetchContent_Declare(quickjs
        URL https://github.com/quickjs-ng/quickjs/archive/1be9d97be830a174ac53ff64fa3d819d264c62df.tar.gz  # v0.19.0
        URL_HASH SHA256=c557a3e5df12ad4d25919b6e09d850ec4e62ad43e7b6690a832d090a25c7bb51
        SYSTEM
        EXCLUDE_FROM_ALL
    )
    FetchContent_MakeAvailable(quickjs)
endblock()

block()
    set(CMAKE_POLICY_DEFAULT_CMP0091 NEW)  # FTXUI asks for CMake 3.12; see the note at QuickJS-ng
    set(FTXUI_ENABLE_INSTALL OFF)
    set(BUILD_SHARED_LIBS OFF)
    FetchContent_Declare(ftxui
        URL https://github.com/ArthurSonzogni/FTXUI/archive/f921fad208912747c17d129a8ef75ec7624b6eec.tar.gz  # v7.0.3
        URL_HASH SHA256=00e1426f5b13d7748af44925768cca3bc4f64aa3b02e4c82567fd85716911a5b
        SYSTEM
        EXCLUDE_FROM_ALL
    )
    FetchContent_MakeAvailable(ftxui)
endblock()
