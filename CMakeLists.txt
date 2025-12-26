cmake_minimum_required(VERSION 4.0)
project(Multivoicer)

message(STATUS "C++ compiler: ${CMAKE_CXX_COMPILER}")
message(STATUS "C++ compiler version: ${CMAKE_CXX_COMPILER_VERSION}")

set(CMAKE_CXX_STANDARD 23)
set(CMAKE_CXX_STANDARD_REQUIRED YES)

add_subdirectory(vendor)

add_executable(Multivoicer main.cpp
        cqueue.h
        src/PGFFT.cpp
        src/PGFFT.h)

target_include_directories(Multivoicer INTERFACE matplot)
target_link_libraries(Multivoicer PRIVATE matplot)
target_compile_features(Multivoicer PRIVATE cxx_std_23)