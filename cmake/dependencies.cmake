# The libraries are git submodules below externals/. The repository holds the commit of each, and the comment at its
# add_subdirectory names the version.

# Said here, because otherwise CMake would only name the first library that it cannot find. Not --recursive: only the
# programs and tests of nghttp2 use its own submodules.
file(STRINGS "${PROJECT_SOURCE_DIR}/.gitmodules" submodule_paths REGEX "path = ")
set(missing_submodules "")
foreach(line IN LISTS submodule_paths)
    string(REGEX REPLACE ".*path = " "" path "${line}")
    # A submodule that has not been checked out is an empty directory.
    file(GLOB content "${PROJECT_SOURCE_DIR}/${path}/*")
    if(NOT content)
        list(APPEND missing_submodules "${path}")
    endif()
endforeach()
if(missing_submodules)
    list(JOIN missing_submodules ", " missing_submodules)
    message(FATAL_ERROR "Libraries are missing: ${missing_submodules}\nGet them with: git submodule update --init")
endif()

add_subdirectory(externals/catch2 SYSTEM)  # v3.16.1
list(APPEND CMAKE_MODULE_PATH "${PROJECT_SOURCE_DIR}/externals/catch2/extras")

if(WIN32)
    set(WIL_BUILD_TESTS OFF)
    set(WIL_BUILD_PACKAGING OFF)
    add_subdirectory(externals/wil SYSTEM)  # v1.0.260126.7
endif()

# Asio's repository has no CMake project, so the target is defined here.
add_library(asio INTERFACE)  # 1.40.0
add_library(asio::asio ALIAS asio)
target_include_directories(asio SYSTEM INTERFACE "${PROJECT_SOURCE_DIR}/externals/asio/include")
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
block()
    set(ZLIB_BUILD_SHARED OFF)
    set(ZLIB_BUILD_TESTING OFF)
    set(ZLIB_INSTALL OFF)
    add_subdirectory(externals/zlib SYSTEM EXCLUDE_FROM_ALL)  # v1.4
    add_library(ZLIB::ZLIB ALIAS zlibstatic)  # zlib gives this name to its shared library only
endblock()

block()
    set(CMAKE_POLICY_DEFAULT_CMP0126 NEW)  # for set(CACHE) in brotli; see the note at curl
    set(BUILD_SHARED_LIBS OFF)
    set(BROTLI_BUILD_TOOLS OFF)
    add_subdirectory(externals/brotli SYSTEM EXCLUDE_FROM_ALL)  # v1.2.1
endblock()

block()
    # zstd asks for CMake 3.10, by whose behavior the C runtime chosen for this project is ignored.
    set(CMAKE_POLICY_DEFAULT_CMP0091 NEW)
    set(CMAKE_POLICY_DEFAULT_CMP0077 NEW)
    set(ZSTD_BUILD_PROGRAMS OFF)
    set(ZSTD_BUILD_TESTS OFF)
    set(ZSTD_BUILD_SHARED OFF)
    set(ZSTD_BUILD_COMPRESSION OFF)  # curl only decompresses
    set(ZSTD_BUILD_DICTBUILDER OFF)
    set(ZSTD_MULTITHREAD_SUPPORT OFF)  # only for compression
    add_subdirectory(externals/zstd/build/cmake SYSTEM EXCLUDE_FROM_ALL)  # v1.6.0
endblock()

block()
    # nghttp2 asks for CMake 3.14, by whose behavior the C runtime chosen for this project is ignored.
    set(CMAKE_POLICY_DEFAULT_CMP0091 NEW)
    set(CMAKE_POLICY_DEFAULT_CMP0126 NEW)  # for set(CACHE) in nghttp2; see the note at curl
    set(ENABLE_LIB_ONLY ON)
    set(ENABLE_DOC OFF)
    set(BUILD_TESTING OFF)
    set(BUILD_SHARED_LIBS OFF)
    set(BUILD_STATIC_LIBS ON)
    add_subdirectory(externals/nghttp2 SYSTEM EXCLUDE_FROM_ALL)  # v1.72.0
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
    # curl calls find_package(ZLIB). CMake takes a package file in this directory before its find module, which would
    # look for an installed zlib. The file is empty, because the target above is all that curl uses.
    file(WRITE "${CMAKE_FIND_PACKAGE_REDIRECTS_DIR}/zlib-config.cmake" "")
    set(CURL_BROTLI ON)
    # curl's find module for brotli only takes paths and names. These names are the targets built above.
    set(BROTLI_INCLUDE_DIR "${PROJECT_SOURCE_DIR}/externals/brotli/c/include")
    set(BROTLIDEC_LIBRARY brotlidec)
    set(BROTLICOMMON_LIBRARY brotlicommon)
    set(CURL_ZSTD ON)
    set(ZSTD_INCLUDE_DIR "${PROJECT_SOURCE_DIR}/externals/zstd/lib")  # found by name, like brotli
    set(ZSTD_LIBRARY libzstd_static)
    set(USE_NGHTTP2 ON)
    set(NGHTTP2_INCLUDE_DIR "${PROJECT_SOURCE_DIR}/externals/nghttp2/lib/includes")  # found by name, like brotli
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
    add_subdirectory(externals/curl SYSTEM EXCLUDE_FROM_ALL)  # curl-8_24_0
endblock()

# Abseil, which RE2 is built on.
block()
    set(ABSL_MSVC_STATIC_RUNTIME ON)  # Abseil sets the C runtime itself, to the DLL one unless told otherwise
    set(BUILD_TESTING OFF)  # Abseil includes CTest, which would turn testing on
    add_subdirectory(externals/abseil-cpp SYSTEM EXCLUDE_FROM_ALL)  # 20260817.0
endblock()

# RE2 takes the Abseil targets declared above.
block()
    set(RE2_INSTALL OFF)
    set(BUILD_SHARED_LIBS OFF)
    set(BUILD_TESTING OFF)  # RE2 includes CTest too
    add_subdirectory(externals/re2 SYSTEM EXCLUDE_FROM_ALL)  # 2026-12-08
endblock()

block()
    set(BUILD_SHARED_LIBS OFF)
    set(BUILD_TESTING OFF)  # Ada includes CTest too
    add_subdirectory(externals/ada SYSTEM EXCLUDE_FROM_ALL)  # v4.1.1
endblock()

block()
    set(SPDLOG_USE_STD_FORMAT ON)  # messages are formatted by the standard library, not by the copy of fmt in spdlog
    set(BUILD_SHARED_LIBS OFF)
    add_subdirectory(externals/spdlog SYSTEM EXCLUDE_FROM_ALL)  # v1.17.0
endblock()

add_subdirectory(externals/glaze SYSTEM EXCLUDE_FROM_ALL)  # v9.1.0
# glaze turns a warning off in everything that links it. Its headers are system headers, so nothing needs that.
set_property(TARGET glaze_glaze PROPERTY INTERFACE_COMPILE_OPTIONS "")

add_subdirectory(externals/tomlplusplus SYSTEM EXCLUDE_FROM_ALL)  # v3.5.2

add_subdirectory(externals/argparse SYSTEM EXCLUDE_FROM_ALL)  # v3.2

block()
    # QuickJS-ng asks for CMake 3.10, by whose behavior the C runtime chosen for this project is ignored and option()
    # discards a value set here.
    set(CMAKE_POLICY_DEFAULT_CMP0091 NEW)
    set(CMAKE_POLICY_DEFAULT_CMP0077 NEW)
    set(QJS_ENABLE_INSTALL OFF)
    set(BUILD_SHARED_LIBS OFF)
    add_subdirectory(externals/quickjs SYSTEM EXCLUDE_FROM_ALL)  # v0.19.0
endblock()

block()
    set(CMAKE_POLICY_DEFAULT_CMP0091 NEW)  # FTXUI asks for CMake 3.12; see the note at QuickJS-ng
    set(FTXUI_ENABLE_INSTALL OFF)
    set(BUILD_SHARED_LIBS OFF)
    add_subdirectory(externals/ftxui SYSTEM EXCLUDE_FROM_ALL)  # v7.0.3
endblock()
