cmake_minimum_required(VERSION 3.20)
project(numkit_pkg VERSION 0.1.0 LANGUAGES CXX)

set(CMAKE_CXX_STANDARD 20)
set(CMAKE_CXX_STANDARD_REQUIRED ON)
set(CMAKE_POSITION_INDEPENDENT_CODE ON)

option(NUMKIT_BUILD_TESTS "Build GoogleTest suite" ON)
option(NUMKIT_PKG_BUILD_TESTS "Build numkit_pkg C++ unit tests" ON)

include(FetchContent)

if(NOT TARGET keel::keel)
    if(NOT DEFINED FETCHCONTENT_SOURCE_DIR_KEEL)
        if(EXISTS "${CMAKE_CURRENT_SOURCE_DIR}/../../../../keelcpp/keel/CMakeLists.txt")
            set(FETCHCONTENT_SOURCE_DIR_KEEL
                "${CMAKE_CURRENT_SOURCE_DIR}/../../../../keelcpp/keel" CACHE PATH "")
        elseif(EXISTS "${CMAKE_CURRENT_SOURCE_DIR}/../../../keelcpp/keel/CMakeLists.txt")
            set(FETCHCONTENT_SOURCE_DIR_KEEL
                "${CMAKE_CURRENT_SOURCE_DIR}/../../../keelcpp/keel" CACHE PATH "")
        elseif(EXISTS "${CMAKE_CURRENT_SOURCE_DIR}/../../keelcpp/keel/CMakeLists.txt")
            set(FETCHCONTENT_SOURCE_DIR_KEEL
                "${CMAKE_CURRENT_SOURCE_DIR}/../../keelcpp/keel" CACHE PATH "")
        endif()
    endif()
    set(KEEL_BUILD_TESTS OFF CACHE BOOL "" FORCE)
    find_package(keel QUIET CONFIG)
    if(NOT TARGET keel::keel)
        FetchContent_Declare(
            keel
            GIT_REPOSITORY https://github.com/keelcpp/keel.git
            GIT_TAG main
        )
        FetchContent_MakeAvailable(keel)
    endif()
endif()

if(NOT TARGET numkit_engine)
    if(EXISTS "${CMAKE_CURRENT_SOURCE_DIR}/../numkit/CMakeLists.txt")
        set(NUMKIT_BUILD_CLI OFF CACHE BOOL "" FORCE)
        set(NUMKIT_BUILD_TESTS OFF CACHE BOOL "" FORCE)
        add_subdirectory("${CMAKE_CURRENT_SOURCE_DIR}/../numkit" _deps/numkit)
    else()
        FetchContent_Declare(
            numkit_core
            GIT_REPOSITORY https://github.com/numkit/numkit.git
            GIT_TAG main
        )
        FetchContent_MakeAvailable(numkit_core)
    endif()
endif()

add_library(numkit_pkg STATIC
    src/pkg_resolve.cpp
    src/pkg_ops.cpp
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
)

add_library(numkit_pkg_hook OBJECT src/pkg_hook.cpp)
target_compile_definitions(numkit_pkg_hook PRIVATE NUMKIT_PKG_STATIC=1)
target_include_directories(numkit_pkg_hook PRIVATE
    ${CMAKE_CURRENT_SOURCE_DIR}/include
)
target_link_libraries(numkit_pkg_hook PRIVATE numkit_engine)
target_link_libraries(numkit_pkg INTERFACE $<TARGET_OBJECTS:numkit_pkg_hook>)

if(MSVC)
    target_compile_options(numkit_pkg PRIVATE /W4 /MP /bigobj)
    target_compile_options(numkit_pkg_hook PRIVATE /W4 /MP /bigobj)
else()
    target_compile_options(numkit_pkg PRIVATE -Wall -Wextra -fPIC)
    target_compile_options(numkit_pkg_hook PRIVATE -Wall -Wextra -fPIC)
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
    target_link_libraries(numkit_pkg_test PRIVATE numkit_pkg keel::keel GTest::gtest_main)
    if(MSVC)
        target_compile_options(numkit_pkg_test PRIVATE /W4 /MP /bigobj)
    else()
        target_compile_options(numkit_pkg_test PRIVATE -Wall -Wextra)
    endif()
    add_test(NAME numkit_pkg_test COMMAND numkit_pkg_test)
endif()
