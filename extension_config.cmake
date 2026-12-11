# Included by DuckDB's build system.

# GCC 14+ emits STB_GNU_UNIQUE defs for ODR-used DuckDB class statics, which collide
# with core's strong defs at link. Kept here so community-extensions builds get it too.
if(CMAKE_CXX_COMPILER_ID STREQUAL "GNU")
    set(CMAKE_CXX_FLAGS "${CMAKE_CXX_FLAGS} -fno-gnu-unique")
endif()

set(ERPL_EDI_EXT_VERSION "")
find_package(Git QUIET)
if(Git_FOUND)
    execute_process(
        COMMAND ${GIT_EXECUTABLE} describe --tags --always --match "v*.*.*"
        WORKING_DIRECTORY ${CMAKE_CURRENT_LIST_DIR}
        RESULT_VARIABLE ERPL_EDI_GIT_RESULT
        OUTPUT_VARIABLE ERPL_EDI_GIT_DESCRIBE
        OUTPUT_STRIP_TRAILING_WHITESPACE
        ERROR_QUIET)
    if(ERPL_EDI_GIT_RESULT EQUAL 0 AND ERPL_EDI_GIT_DESCRIBE MATCHES "^v[0-9]+\\.[0-9]+\\.[0-9]+(-[a-zA-Z0-9\\.]+)?$")
        set(ERPL_EDI_EXT_VERSION "${ERPL_EDI_GIT_DESCRIBE}")
    endif()
endif()
if(ERPL_EDI_EXT_VERSION STREQUAL "")
    duckdb_extension_load(erpl_edi SOURCE_DIR ${CMAKE_CURRENT_LIST_DIR} LOAD_TESTS)
else()
    duckdb_extension_load(erpl_edi SOURCE_DIR ${CMAKE_CURRENT_LIST_DIR} LOAD_TESTS
        EXTENSION_VERSION ${ERPL_EDI_EXT_VERSION})
endif()

# DuckDB 2.0's test runner skips `require erpl_edi` tests unless the extension is
# statically linked into the unittest binary (anofox-forecast pattern).
if(COMMAND duckdb_extension_statically_link)
    duckdb_extension_statically_link(erpl_edi json)
endif()

# json is needed by the SQL layer (JSON -> VARIANT / json_transform).
duckdb_extension_load(json)
