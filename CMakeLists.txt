cmake_minimum_required(VERSION 3.5)

set(TARGET_NAME erpl_edi)
set(EXTENSION_NAME ${TARGET_NAME}_extension)
set(LOADABLE_EXTENSION_NAME ${TARGET_NAME}_loadable_extension)

project(${TARGET_NAME})

set(CMAKE_CXX_STANDARD "17" CACHE STRING "C++ standard to enforce")
set(CMAKE_CXX_STANDARD_REQUIRED ON)

# vcpkg: OpenSSL (telemetry HTTPS), pugixml (XML core), zlib (PDF FlateDecode).
find_package(OpenSSL REQUIRED)
find_package(pugixml CONFIG REQUIRED)
find_package(ZLIB REQUIRED)

include_directories(
    src/include
    src/edi
    ${CMAKE_CURRENT_SOURCE_DIR}/duckdb/third_party
    ${CMAKE_CURRENT_SOURCE_DIR}/duckdb/third_party/httplib
    posthog-telemetry/include
    datazoo-ai-secret/include
    rust/include
)

set(DUCKDB_THIRD_PARTY "${CMAKE_CURRENT_SOURCE_DIR}/duckdb/third_party")
add_subdirectory(posthog-telemetry)
set(DATAZOO_BANNER_TELEMETRY ON CACHE BOOL "" FORCE)
add_subdirectory(datazoo-banner)

# The HTTP client that our extensions share, for the LLM extraction (docs/design/datazoo-http-move.md). It compiles
# DuckDB's httplib in a namespace of its own, so it does not meet the telemetry's. duckdb-compat comes first: it takes
# the include path from that target. Its login classes and its old client are not used here.
if(NOT TARGET duckdb_compat)
    add_subdirectory(duckdb-compat)
endif()
set(DATAZOO_HTTP_TRANSPORT ON CACHE BOOL "" FORCE)
set(DATAZOO_OAUTH2_OLD_CLIENT OFF CACHE BOOL "" FORCE)
if(NOT TARGET datazoo_oauth2)
    add_subdirectory(datazoo-http)
endif()

# Rust staticlib (rust/erpl-edi-rs) linked through corrosion. Typst PDF rendering
# will live there (P2). Target selection follows anofox-forecast: the CI tools pass
# OS_NAME/OS_ARCH, local builds fall back to the rustc host.
# The C library follows the DuckDB platform (the musl images set DUCKDB_PLATFORM=linux_*_musl), never which rustup
# targets happen to be installed: a musl staticlib in a glibc extension mixes two C libraries.
set(Rust_CARGO_TARGET "")
if("$ENV{DUCKDB_PLATFORM}" MATCHES "musl")
    set(ERPL_RUST_LIBC "musl")
else()
    set(ERPL_RUST_LIBC "gnu")
endif()
if("${OS_NAME}" STREQUAL "linux")
    if("${OS_ARCH}" STREQUAL "arm64" OR "${CMAKE_CXX_COMPILER}" MATCHES "aarch64")
        set(Rust_CARGO_TARGET "aarch64-unknown-linux-${ERPL_RUST_LIBC}")
    else()
        set(Rust_CARGO_TARGET "x86_64-unknown-linux-${ERPL_RUST_LIBC}")
    endif()
elseif("${OS_NAME}" STREQUAL "osx")
    if("${OSX_BUILD_ARCH}" STREQUAL "arm64" OR "${OS_ARCH}" STREQUAL "arm64")
        set(Rust_CARGO_TARGET "aarch64-apple-darwin")
    elseif("${OSX_BUILD_ARCH}" STREQUAL "x86_64")
        set(Rust_CARGO_TARGET "x86_64-apple-darwin")
    endif()
elseif(WIN32)
    if(MSVC AND "${OS_ARCH}" STREQUAL "arm64")
        set(Rust_CARGO_TARGET "aarch64-pc-windows-msvc")
    elseif(MSVC AND "${OS_ARCH}" STREQUAL "amd64")
        set(Rust_CARGO_TARGET "x86_64-pc-windows-msvc")
    endif()
endif()
if("${Rust_CARGO_TARGET}" STREQUAL "")
    execute_process(COMMAND rustc --version --verbose OUTPUT_VARIABLE _RUSTC_VERBOSE ERROR_QUIET)
    if(_RUSTC_VERBOSE MATCHES "host: ([a-zA-Z0-9_-]+)")
        set(Rust_CARGO_TARGET "${CMAKE_MATCH_1}")
    endif()
endif()
message(STATUS "erpl_edi Rust_CARGO_TARGET: ${Rust_CARGO_TARGET}")

include(FetchContent)
FetchContent_Declare(
    Corrosion
    GIT_REPOSITORY https://github.com/corrosion-rs/corrosion.git
    GIT_TAG v0.6.1
)
FetchContent_MakeAvailable(Corrosion)
corrosion_import_crate(MANIFEST_PATH ${CMAKE_CURRENT_SOURCE_DIR}/rust/Cargo.toml CRATES erpl-edi-rs)
if(CMAKE_BUILD_TYPE STREQUAL "Release")
    corrosion_set_env_vars(erpl_edi_rs "CARGO_PROFILE_RELEASE_LTO=true")
endif()

# The DuckDB-free format core (src/edi) and the DuckDB layer (src/*.cpp).
# Globbed on purpose: parallel streams add files without touching this list.
file(GLOB EDI_CORE_SOURCES CONFIGURE_DEPENDS ${CMAKE_CURRENT_SOURCE_DIR}/src/edi/*.cpp)
file(GLOB EDI_DUCKDB_SOURCES CONFIGURE_DEPENDS ${CMAKE_CURRENT_SOURCE_DIR}/src/*.cpp)
set(EXTENSION_SOURCES ${EDI_DUCKDB_SOURCES} ${EDI_CORE_SOURCES})

build_static_extension(${TARGET_NAME} ${EXTENSION_SOURCES})
build_loadable_extension(${TARGET_NAME} " " ${EXTENSION_SOURCES})

set_target_properties(${EXTENSION_NAME} ${LOADABLE_EXTENSION_NAME}
                      PROPERTIES CXX_STANDARD 17 CXX_STANDARD_REQUIRED ON)

if(CMAKE_CXX_COMPILER_ID STREQUAL "GNU")
    target_compile_options(${EXTENSION_NAME} PRIVATE -fno-gnu-unique)
    target_compile_options(${LOADABLE_EXTENSION_NAME} PRIVATE -fno-gnu-unique)
endif()

foreach(t ${EXTENSION_NAME} ${LOADABLE_EXTENSION_NAME})
    target_link_libraries(${t} datazoo_http_duckdb datazoo_http_transport datazoo_oauth2)
    target_link_libraries(${t} pugixml::pugixml ZLIB::ZLIB posthog_telemetry datazoo_banner OpenSSL::SSL OpenSSL::Crypto)
    target_link_libraries(${t} erpl_edi_rs)
    if(APPLE)
        target_link_libraries(${t} "-framework CoreFoundation" "-framework Security")
    elseif(WIN32)
        target_link_libraries(${t} ws2_32 userenv bcrypt ntdll)
    elseif(UNIX)
        target_link_libraries(${t} dl pthread)
    endif()
endforeach()

# The Rust library must be in the DuckDB export set too (the extension links it).
install(TARGETS erpl_edi_rs
  EXPORT "${DUCKDB_EXPORT_SET}"
  LIBRARY DESTINATION "${INSTALL_LIB_DIR}"
  ARCHIVE DESTINATION "${INSTALL_LIB_DIR}")

install(
  TARGETS ${EXTENSION_NAME}
  EXPORT "${DUCKDB_EXPORT_SET}"
  LIBRARY DESTINATION "${INSTALL_LIB_DIR}"
  ARCHIVE DESTINATION "${INSTALL_LIB_DIR}")
