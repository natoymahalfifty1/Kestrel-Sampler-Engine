cmake_minimum_required(VERSION 3.20)
project(KestrelDsp007Bench LANGUAGES CXX)

get_filename_component(KESTREL_ROOT "${CMAKE_CURRENT_SOURCE_DIR}/../../.." ABSOLUTE)
add_subdirectory("${KESTREL_ROOT}" "${CMAKE_CURRENT_BINARY_DIR}/kestrel_build" EXCLUDE_FROM_ALL)

add_executable(dsp007_bench "${CMAKE_CURRENT_SOURCE_DIR}/dsp007_bench.cpp")
target_link_libraries(dsp007_bench PRIVATE kestrel_core)
target_compile_features(dsp007_bench PRIVATE cxx_std_20)
if(MSVC)
    target_compile_options(dsp007_bench PRIVATE /O2 /W4 /WX /permissive-)
else()
    target_compile_options(dsp007_bench PRIVATE -O3 -Wall -Wextra -Wpedantic -Werror)
endif()
