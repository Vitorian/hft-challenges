cmake_minimum_required(VERSION 3.20)
project(challenge-21-implied-curve LANGUAGES CXX)

add_executable(benchmark benchmark.cpp solution/solution.cpp)

if(EXISTS ${CMAKE_CURRENT_SOURCE_DIR}/../common/challenge.cmake)
    include(${CMAKE_CURRENT_SOURCE_DIR}/../common/challenge.cmake)
elseif(EXISTS ${CMAKE_CURRENT_SOURCE_DIR}/common/challenge.cmake)
    include(${CMAKE_CURRENT_SOURCE_DIR}/common/challenge.cmake)
else()
    target_compile_features(benchmark PRIVATE cxx_std_20)
    target_compile_options(benchmark PRIVATE -O2 -march=native)
endif()
