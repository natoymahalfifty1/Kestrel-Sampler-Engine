cmake_minimum_required(VERSION 3.20)

project(KestrelSamplerEngine
    VERSION 0.1.0
    DESCRIPTION "Portable multisample instrument engine"
    LANGUAGES CXX
)

option(KESTREL_BUILD_TESTS "Build Kestrel unit tests" ON)

add_library(kestrel_core
    src/audio_buffer.cpp
)

target_include_directories(kestrel_core
    PUBLIC
        $<BUILD_INTERFACE:${CMAKE_CURRENT_SOURCE_DIR}/include>
)

target_compile_features(kestrel_core PUBLIC cxx_std_20)

if(MSVC)
    target_compile_options(kestrel_core PRIVATE /W4 /WX /permissive-)
else()
    target_compile_options(kestrel_core PRIVATE -Wall -Wextra -Wpedantic -Werror)
endif()

if(KESTREL_BUILD_TESTS)
    enable_testing()

    add_executable(kestrel_core_tests
        tests/audio_buffer_tests.cpp
    )
    target_link_libraries(kestrel_core_tests PRIVATE kestrel_core)
    target_compile_features(kestrel_core_tests PRIVATE cxx_std_20)

    if(MSVC)
        target_compile_options(kestrel_core_tests PRIVATE /W4 /WX /permissive-)
    else()
        target_compile_options(kestrel_core_tests PRIVATE -Wall -Wextra -Wpedantic -Werror)
    endif()

    add_test(NAME kestrel_core_tests COMMAND kestrel_core_tests)
endif()
