# Fails when an object was compiled from a header that it may not include: one of the Windows SDK other than the C
# runtime, one of src/ outside the directories of ALLOWED, or one of those that read or write files.
# Takes NINJA, BUILD_DIR, SOURCE_DIR, OBJECTS, the absolute paths of the objects, and ALLOWED, the names of the
# directories with `|` between them.

# Windows does not tell paths apart by case.
string(TOLOWER "${SOURCE_DIR}/src/" sources)
string(LENGTH "${sources}" sources_length)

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

    string(TOLOWER "${deps}" lower)
    string(REGEX MATCHALL "[^ \r\n][^\r\n]*" lines "${lower}")
    foreach(line IN LISTS lines)
        string(FIND "${line}" "${sources}" at)
        if(NOT at EQUAL 0)
            continue()
        endif()
        string(SUBSTRING "${line}" ${sources_length} -1 header)
        if(NOT header MATCHES "^(${ALLOWED})/"
           OR header MATCHES "^(model/(config_file|queue_file|completion_log)|base/file)\\.h$")
            message(FATAL_ERROR "${target} includes src/${header}, which it may not")
        endif()
    endforeach()

    # The SDK keeps its headers in include/<version>/<directory>.
    string(REGEX MATCHALL "[^\n]*/[Ii]nclude/10\\.[0-9.]+/(um|shared|winrt)/[^\n]*" found "${deps}")
    if(found)
        list(JOIN found "\n" found)
        message(FATAL_ERROR "${target} includes system headers:\n${found}")
    endif()
endforeach()
