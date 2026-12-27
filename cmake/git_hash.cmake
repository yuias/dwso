# Writes OUTPUT, a header that names the commit of the repository in SOURCE_DIR. It is run at every build and leaves the
# file as it is while the commit is the same, so that nothing is compiled again for it.
find_program(GIT git)
set(result 1)
if(GIT)
    execute_process(COMMAND "${GIT}" rev-parse --short HEAD
        WORKING_DIRECTORY "${SOURCE_DIR}"
        OUTPUT_VARIABLE hash
        OUTPUT_STRIP_TRAILING_WHITESPACE
        RESULT_VARIABLE result
        ERROR_QUIET)
endif()
if(NOT result EQUAL 0)
    set(hash unknown)
endif()
file(CONFIGURE OUTPUT "${OUTPUT}" CONTENT "#define DWSO_GIT_HASH \"@hash@\"\n" @ONLY)
