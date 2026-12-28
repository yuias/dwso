# Settings for the code of this repository. Libraries keep their own warning levels.
function(dwso_configure_target target)
    set(warnings
        -Wall -Wextra -Wpedantic -Werror
        -Wconversion -Wsign-conversion -Wshadow -Wold-style-cast
        -Wnon-virtual-dtor -Woverloaded-virtual -Wthread-safety
    )
    # Not for the resource compiler, which does not know these options.
    target_compile_options(${target} PRIVATE "$<$<COMPILE_LANGUAGE:C,CXX>:${warnings}>")
    # ThreadCheck has a member only with this, so every target of one build has to agree on it.
    target_compile_definitions(${target} PRIVATE "$<$<OR:$<CONFIG:Debug>,$<BOOL:${DWSO_ASAN}>>:DWSO_THREAD_CHECKS>")
    if(WIN32)
        target_compile_definitions(${target} PRIVATE UNICODE _UNICODE NOMINMAX WIN32_LEAN_AND_MEAN)
    endif()
endfunction()

# The icon, the version and the description that Windows shows for a program.
# OUTPUT_NAME, if any, is set before the call.
function(dwso_add_resources target description)
    get_target_property(name ${target} OUTPUT_NAME)
    if(NOT name)
        set(name ${target})
    endif()
    set(script "${CMAKE_CURRENT_BINARY_DIR}/${target}.rc")
    configure_file("${PROJECT_SOURCE_DIR}/cmake/program.rc.in" "${script}" @ONLY)
    target_sources(${target} PRIVATE "${script}")
    # The resource compiler records no dependencies, so without this a change of the icon alone would build nothing.
    set_source_files_properties("${script}" PROPERTIES OBJECT_DEPENDS "${PROJECT_SOURCE_DIR}/apps/dwso.ico")
endfunction()
