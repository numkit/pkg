cmake_minimum_required(VERSION 3.20)
project(numkit_pkg VERSION 0.2.0 LANGUAGES CXX)

set(CMAKE_CXX_STANDARD 20)
set(CMAKE_CXX_STANDARD_REQUIRED ON)
if(NOT EMSCRIPTEN)
    set(CMAKE_POSITION_INDEPENDENT_CODE ON)
    if(UNIX)
        set(KEEL_HTTP_USE_KEEL_NET ON CACHE BOOL "" FORCE)
    endif()
endif()

option(NUMKIT_BUILD_TESTS "Build GoogleTest suite" ON)
option(NUMKIT_PKG_BUILD_TESTS "Build numkit_pkg C++ unit tests" ON)

include(FetchContent)

function(_numkit_pkg_ensure_keel_dep _var_prefix _target _dir_name _git_url _git_tag)
    if(TARGET "${_target}")
        return()
    endif()
    string(TOLOWER "${_var_prefix}" _pkg_lower)
    find_package(${_pkg_lower} QUIET CONFIG)
    if(TARGET "keel::${_pkg_lower}" AND NOT TARGET "${_target}")
        add_library("${_target}" ALIAS "keel::${_pkg_lower}")
    endif()
    if(TARGET "${_target}")
        return()
    endif()
    if(NOT DEFINED FETCHCONTENT_SOURCE_DIR_${_var_prefix})
        foreach(_cand
            "${CMAKE_CURRENT_SOURCE_DIR}/../../../../keelcpp/${_dir_name}"
            "${CMAKE_CURRENT_SOURCE_DIR}/../../../keelcpp/${_dir_name}"
            "${CMAKE_CURRENT_SOURCE_DIR}/../../keelcpp/${_dir_name}"
        )
            if(EXISTS "${_cand}/CMakeLists.txt")
                set(FETCHCONTENT_SOURCE_DIR_${_var_prefix} "${_cand}" CACHE PATH "" FORCE)
                break()
            endif()
        endforeach()
    endif()
    set(${_var_prefix}_BUILD_TESTS OFF CACHE BOOL "" FORCE)
    set(KEEL_BUILD_TESTS OFF CACHE BOOL "" FORCE)
    FetchContent_Declare(
        ${_pkg_lower}
        GIT_REPOSITORY "${_git_url}"
        GIT_TAG "${_git_tag}"
    )
    FetchContent_MakeAvailable(${_pkg_lower})
endfunction()

_numkit_pkg_ensure_keel_dep(KEEL "keel::keel" "keel" "https://github.com/keelcpp/keel.git" "main")
_numkit_pkg_ensure_keel_dep(KEEL_COMPRESS "keel::compress" "compress" "https://github.com/keelcpp/compress.git" "main")
_numkit_pkg_ensure_keel_dep(KEEL_ARCHIVE "keel::archive" "archive" "https://github.com/keelcpp/archive.git" "main")
_numkit_pkg_ensure_keel_dep(KEEL_CRYPTO "keel::crypto" "crypto" "https://github.com/keelcpp/crypto.git" "main")
_numkit_pkg_ensure_keel_dep(KEEL_JSON "keel::json" "json" "https://github.com/keelcpp/json.git" "main")
_numkit_pkg_ensure_keel_dep(KEEL_HTTP "keel::http" "http" "https://github.com/keelcpp/http.git" "main")

if(NOT TARGET numkit_engine)
    if(EXISTS "${CMAKE_CURRENT_SOURCE_DIR}/../engine/CMakeLists.txt")
        set(NUMKIT_BUILD_CLI OFF CACHE BOOL "" FORCE)
        set(NUMKIT_BUILD_TESTS OFF CACHE BOOL "" FORCE)
        add_subdirectory("${CMAKE_CURRENT_SOURCE_DIR}/../engine" _deps/engine)
    else()
        FetchContent_Declare(
            numkit_engine
            GIT_REPOSITORY https://github.com/numkit/engine.git
            GIT_TAG main
        )
        FetchContent_MakeAvailable(numkit_engine)
    endif()
endif()

add_library(numkit_pkg STATIC
    src/archive_codec.cpp
    src/artifact_fetcher.cpp
    src/pkg_manifest.cpp
    src/pkg_pack_ops.cpp
    src/pkg_archive_ops.cpp
    src/pkg_catalog_ops.cpp
    src/pkg_source_ops.cpp
    src/pkg_resolve.cpp
    src/module.cpp
)
add_library(numkit::pkg ALIAS numkit_pkg)

target_compile_definitions(numkit_pkg PUBLIC NUMKIT_PKG_STATIC=1)

target_include_directories(numkit_pkg
    PUBLIC
        $<BUILD_INTERFACE:${CMAKE_CURRENT_SOURCE_DIR}/include>
        $<INSTALL_INTERFACE:include>
    PRIVATE
        ${CMAKE_CURRENT_SOURCE_DIR}/src
)

target_link_libraries(numkit_pkg
    PUBLIC
        numkit_engine
    PRIVATE
        keel::keel
        keel::compress
        keel::archive
        keel::crypto
        keel::json
        keel::http
)

if(MSVC)
    target_compile_options(numkit_pkg PRIVATE /W4 /MP /bigobj)
elseif(NOT EMSCRIPTEN)
    target_compile_options(numkit_pkg PRIVATE -Wall -Wextra -fPIC)
else()
    target_compile_options(numkit_pkg PRIVATE -Wall -Wextra)
endif()

if(COMMAND keel_enforce_guidelines)
    set(_NK_PKG_GUIDELINE_DEFS "")
    if(MSVC)
        set(_NK_PKG_GUIDELINE_DEFS COMPILE_DEFINITIONS "__EXCEPTIONS=1")
    endif()
    keel_enforce_guidelines(numkit_pkg
        SCOPE ALL
        BAN_RAW_INTS ALL
        BAN_RAW_FLOATS ALL
        BAN_ARITHMETIC_STATIC_CAST ALL
        ALLOW_STDEXCEPT OFF
        ALLOW_STDEXCEPT_IN_HEADERS OFF
        HEADERS_DIR "${CMAKE_CURRENT_SOURCE_DIR}/include"
        ALLOWED_ANGLE_PREFIXES "keel/" "numkit/"
        STANDALONE_HEADERS ${NUMKIT_PKG_BUILD_TESTS}
        ${_NK_PKG_GUIDELINE_DEFS}
        WARNINGS OFF
    )
endif()

if(NUMKIT_PKG_BUILD_TESTS AND NUMKIT_BUILD_TESTS)
    enable_testing()
    if(NOT TARGET GTest::gtest_main)
        set(gtest_force_shared_crt ON CACHE BOOL "" FORCE)
        set(BUILD_GMOCK OFF CACHE BOOL "" FORCE)
        set(INSTALL_GTEST OFF CACHE BOOL "" FORCE)
        FetchContent_Declare(
            googletest
            GIT_REPOSITORY https://github.com/google/googletest.git
            GIT_TAG v1.14.0
            GIT_SHALLOW TRUE
        )
        FetchContent_MakeAvailable(googletest)
    endif()

    add_executable(numkit_pkg_test tests/cpp_api_test.cpp)
    target_link_libraries(numkit_pkg_test PRIVATE
        numkit_pkg
        keel::keel
        keel::compress
        keel::archive
        keel::crypto
        keel::json
        GTest::gtest_main
    )
    if(TARGET numkit_m_lang)
        target_link_libraries(numkit_pkg_test PRIVATE numkit_m_lang)
        target_compile_definitions(numkit_pkg_test PRIVATE NUMKIT_PKG_TEST_HAS_M_LANG=1)
    endif()
    if(MSVC)
        target_compile_options(numkit_pkg_test PRIVATE /W4 /MP /bigobj)
    else()
        target_compile_options(numkit_pkg_test PRIVATE -Wall -Wextra)
    endif()
    add_test(NAME numkit_pkg_test COMMAND numkit_pkg_test)
endif()
