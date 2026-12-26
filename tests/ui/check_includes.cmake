# Fails when an object was compiled from a header of the Windows SDK other than the C runtime.
# Takes NINJA, BUILD_DIR and OBJECTS, the absolute paths of the objects.
foreach(object IN LISTS OBJECTS)
    # ninja finds a target only under the path that build.ninja uses.
    file(RELATIVE_PATH target "${BUILD_DIR}" "${object}")
    execute_process(
        COMMAND "${NINJA}" -C "${BUILD_DIR}" -t deps "${target}"
        OUTPUT_VARIABLE deps
        RESULT_VARIABLE result
    )
    # ninja exits with 0 for a target it knows nothing about, which would pass the check without checking.
    if(NOT result EQUAL 0 OR NOT deps MATCHES "#deps [0-9]+, deps mtime [0-9]+ \\(VALID\\)")
        message(FATAL_ERROR "No current dependencies for ${target}:\n${deps}")
    endif()

    string(REPLACE "\\" "/" deps "${deps}")
    # The SDK keeps its headers in include/<version>/<directory>.
    string(REGEX MATCHALL "[^\n]*/[Ii]nclude/10\\.[0-9.]+/(um|shared|winrt)/[^\n]*" found "${deps}")
    if(found)
        list(JOIN found "\n" found)
        message(FATAL_ERROR "${target} includes system headers:\n${found}")
    endif()
endforeach()
