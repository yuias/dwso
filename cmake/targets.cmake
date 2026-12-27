# Settings for the code of this repository. Libraries keep their own warning levels.
function(dwso_configure_target target)
    target_compile_options(${target} PRIVATE
        -Wall -Wextra -Wpedantic -Werror
        -Wconversion -Wsign-conversion -Wshadow -Wold-style-cast
        -Wnon-virtual-dtor -Woverloaded-virtual -Wthread-safety
    )
    # ThreadCheck has a member only with this, so every target of one build has to agree on it.
    target_compile_definitions(${target} PRIVATE "$<$<OR:$<CONFIG:Debug>,$<BOOL:${DWSO_ASAN}>>:DWSO_THREAD_CHECKS>")
    if(WIN32)
        target_compile_definitions(${target} PRIVATE UNICODE _UNICODE NOMINMAX WIN32_LEAN_AND_MEAN)
    endif()
endfunction()
