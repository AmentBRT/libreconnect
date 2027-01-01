option(LIBRECONNECT_ENABLE_TINYASR "Enable offline speech-to-text via TinyASR (requires Rust >= 1.85)" ON)
option(LIBRECONNECT_REQUIRE_TINYASR "Fail CMake configuration if TinyASR cannot be enabled" OFF)
option(TINYASR_CARGO_OFFLINE "Pass --offline to Cargo when building TinyASR" OFF)
set(TINYASR_ROOT "" CACHE PATH "Optional path to a local dkaraush/tinyasr checkout for offline builds")
set(TINYASR_COMMIT "39021c5372df3d311c9968583c60331e03ab097b")

if(NOT LIBRECONNECT_ENABLE_TINYASR)
    message(STATUS "LibreConnect: TinyASR disabled by LIBRECONNECT_ENABLE_TINYASR=OFF")
    return()
endif()

macro(_tinyasr_fail_or_disable _msg)
    if(LIBRECONNECT_REQUIRE_TINYASR)
        message(FATAL_ERROR "${_msg}")
    else()
        message(WARNING "${_msg} — disabling TinyASR")
        return()
    endif()
endmacro()

find_program(CARGO_EXECUTABLE cargo)
find_program(RUSTC_EXECUTABLE rustc)

if(NOT CARGO_EXECUTABLE OR NOT RUSTC_EXECUTABLE)
    if(LIBRECONNECT_REQUIRE_TINYASR)
        message(FATAL_ERROR "LibreConnect: Rust/Cargo not found but LIBRECONNECT_REQUIRE_TINYASR=ON")
    else()
        message(STATUS "LibreConnect: Rust/Cargo not found — building without TinyASR offline transcription")
        return()
    endif()
endif()

execute_process(
    COMMAND "${RUSTC_EXECUTABLE}" --version
    OUTPUT_VARIABLE _rustc_version_out
    OUTPUT_STRIP_TRAILING_WHITESPACE
    RESULT_VARIABLE _rustc_rc
)

if(NOT _rustc_rc EQUAL 0 OR NOT _rustc_version_out MATCHES "rustc ([0-9]+\\.[0-9]+\\.[0-9]+)")
    _tinyasr_fail_or_disable("LibreConnect: could not parse rustc version ('${_rustc_version_out}')")
endif()

set(_rustc_ver "${CMAKE_MATCH_1}")
if(_rustc_ver VERSION_LESS "1.85.0")
    _tinyasr_fail_or_disable("LibreConnect: TinyASR requires rustc >= 1.85.0 for edition 2024 (found ${_rustc_ver})")
endif()

if(NOT "${TINYASR_ROOT}" STREQUAL "")
    if(NOT EXISTS "${TINYASR_ROOT}/Cargo.toml")
        message(FATAL_ERROR "LibreConnect: TINYASR_ROOT='${TINYASR_ROOT}' does not contain Cargo.toml")
    endif()
    set(TINYASR_SRC_DIR "${TINYASR_ROOT}")
    message(STATUS "LibreConnect: using local TinyASR checkout at ${TINYASR_SRC_DIR}")
else()
    find_package(Git QUIET)
    if(NOT Git_FOUND)
        _tinyasr_fail_or_disable("LibreConnect: Git not found and TINYASR_ROOT not set")
    endif()

    set(TINYASR_SRC_DIR "${CMAKE_CURRENT_BINARY_DIR}/_deps/tinyasr-src")
    set(_need_clone TRUE)
    if(EXISTS "${TINYASR_SRC_DIR}/Cargo.toml" AND EXISTS "${TINYASR_SRC_DIR}/.git")
        execute_process(
            COMMAND "${GIT_EXECUTABLE}" -C "${TINYASR_SRC_DIR}" rev-parse HEAD
            OUTPUT_VARIABLE _tinyasr_head
            OUTPUT_STRIP_TRAILING_WHITESPACE
            RESULT_VARIABLE _git_rev_rc
        )
        if(_git_rev_rc EQUAL 0 AND "${_tinyasr_head}" STREQUAL "${TINYASR_COMMIT}")
            set(_need_clone FALSE)
        else()
            message(STATUS "LibreConnect: updating TinyASR checkout (${_tinyasr_head} -> ${TINYASR_COMMIT})...")
            execute_process(
                COMMAND "${GIT_EXECUTABLE}" -C "${TINYASR_SRC_DIR}" fetch --depth 1 origin "${TINYASR_COMMIT}"
                RESULT_VARIABLE _git_fetch_rc
            )
            execute_process(
                COMMAND "${GIT_EXECUTABLE}" -C "${TINYASR_SRC_DIR}" checkout "${TINYASR_COMMIT}"
                RESULT_VARIABLE _git_upd_rc
            )
            if(_git_fetch_rc EQUAL 0 AND _git_upd_rc EQUAL 0)
                set(_need_clone FALSE)
            endif()
        endif()
    endif()

    if(_need_clone)
        message(STATUS "LibreConnect: fetching TinyASR sources (sparse checkout at ${TINYASR_COMMIT})...")
        file(REMOVE_RECURSE "${TINYASR_SRC_DIR}")
        execute_process(
            COMMAND "${GIT_EXECUTABLE}" clone --filter=blob:none --no-checkout
                https://github.com/dkaraush/tinyasr.git "${TINYASR_SRC_DIR}"
            RESULT_VARIABLE _git_clone_rc
        )
        if(NOT _git_clone_rc EQUAL 0)
            _tinyasr_fail_or_disable("LibreConnect: failed to clone TinyASR")
        endif()
        execute_process(
            COMMAND "${GIT_EXECUTABLE}" -C "${TINYASR_SRC_DIR}" sparse-checkout set --no-cone
                /Cargo.toml /LICENSE /README.md /src /include
            RESULT_VARIABLE _git_sparse_rc
        )
        execute_process(
            COMMAND "${GIT_EXECUTABLE}" -C "${TINYASR_SRC_DIR}" checkout "${TINYASR_COMMIT}"
            RESULT_VARIABLE _git_checkout_rc
        )
        if(NOT _git_sparse_rc EQUAL 0 OR NOT _git_checkout_rc EQUAL 0 OR NOT EXISTS "${TINYASR_SRC_DIR}/Cargo.toml")
            _tinyasr_fail_or_disable("LibreConnect: failed to sparse-checkout TinyASR at ${TINYASR_COMMIT}")
        endif()
    endif()
endif()

set(TINYASR_CARGO_TARGET_DIR "${CMAKE_CURRENT_BINARY_DIR}/tinyasr-cargo-target")
if(MSVC)
    set(TINYASR_LIB_PATH "${TINYASR_CARGO_TARGET_DIR}/release/tinyasr.lib")
else()
    set(TINYASR_LIB_PATH "${TINYASR_CARGO_TARGET_DIR}/release/libtinyasr.a")
endif()

file(GLOB_RECURSE _tinyasr_rs_deps CONFIGURE_DEPENDS "${TINYASR_SRC_DIR}/src/*.rs")
set(_tinyasr_build_deps
    "${TINYASR_SRC_DIR}/Cargo.toml"
    "${TINYASR_SRC_DIR}/include/tinyasr.h"
    ${_tinyasr_rs_deps}
)
if(EXISTS "${TINYASR_SRC_DIR}/Cargo.lock")
    list(APPEND _tinyasr_build_deps "${TINYASR_SRC_DIR}/Cargo.lock")
endif()
if(EXISTS "${TINYASR_SRC_DIR}/build.rs")
    list(APPEND _tinyasr_build_deps "${TINYASR_SRC_DIR}/build.rs")
endif()

set(_tinyasr_cargo_args
    build
    --release
    --features c-api
    --manifest-path "${TINYASR_SRC_DIR}/Cargo.toml"
    --target-dir "${TINYASR_CARGO_TARGET_DIR}"
)
if(TINYASR_CARGO_OFFLINE)
    list(APPEND _tinyasr_cargo_args --offline)
endif()
if(EXISTS "${TINYASR_SRC_DIR}/Cargo.lock")
    list(APPEND _tinyasr_cargo_args --locked)
endif()

add_custom_command(
    OUTPUT "${TINYASR_LIB_PATH}"
    COMMAND "${CARGO_EXECUTABLE}" ${_tinyasr_cargo_args}
    DEPENDS ${_tinyasr_build_deps}
    COMMENT "Building TinyASR static C library (Rust ${_rustc_ver})"
    USES_TERMINAL
)

add_custom_target(tinyasr_build DEPENDS "${TINYASR_LIB_PATH}")

add_library(tinyasr_static STATIC IMPORTED GLOBAL)
add_dependencies(tinyasr_static tinyasr_build)
set_target_properties(tinyasr_static PROPERTIES
    IMPORTED_CONFIGURATIONS "RELEASE"
    IMPORTED_LOCATION "${TINYASR_LIB_PATH}"
    IMPORTED_LOCATION_RELEASE "${TINYASR_LIB_PATH}"
    INTERFACE_INCLUDE_DIRECTORIES "${TINYASR_SRC_DIR}/include"
)

if(WIN32)
    set(_tinyasr_sys_libs ws2_32 userenv bcrypt ntdll advapi32 synchronization)
elseif(UNIX AND NOT APPLE)
    find_package(Threads REQUIRED)
    set(_tinyasr_sys_libs Threads::Threads ${CMAKE_DL_LIBS} m)
else()
    set(_tinyasr_sys_libs)
endif()

target_link_libraries(libreconnect_lib PUBLIC tinyasr_static ${_tinyasr_sys_libs})
target_compile_definitions(libreconnect_lib PUBLIC LIBRECONNECT_HAS_TINYASR=1)
message(STATUS "LibreConnect: TinyASR enabled (rustc ${_rustc_ver}, source: ${TINYASR_SRC_DIR})")
