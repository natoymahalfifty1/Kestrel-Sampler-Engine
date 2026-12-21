cmake_minimum_required(VERSION 3.20)
project(KestrelDsp004Bench LANGUAGES CXX)

get_filename_component(KESTREL_ROOT "${CMAKE_CURRENT_SOURCE_DIR}/../../.." ABSOLUTE)
add_subdirectory("${KESTREL_ROOT}" "${CMAKE_CURRENT_BINARY_DIR}/kestrel_build" EXCLUDE_FROM_ALL)

add_executable(dsp004_bus_bench "${CMAKE_CURRENT_SOURCE_DIR}/dsp004_bus_bench.cpp")
target_link_libraries(dsp004_bus_bench PRIVATE kestrel_core)
target_compile_features(dsp004_bus_bench PRIVATE cxx_std_20)
if(MSVC)
    target_compile_options(dsp004_bus_bench PRIVATE /O2 /W4 /WX /permissive-)
else()
    target_compile_options(dsp004_bus_bench PRIVATE -O3 -Wall -Wextra -Wpedantic -Werror)
endif()
