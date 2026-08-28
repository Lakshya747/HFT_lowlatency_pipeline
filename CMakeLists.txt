cmake_minimum_required(VERSION 3.15)
project(low_latency_pipeline CXX)

set(CMAKE_CXX_STANDARD 20)
set(CMAKE_CXX_STANDARD_REQUIRED ON)

# Source files
set(SOURCES
    main.cpp
)

add_executable(low_latency_pipeline ${SOURCES})

# Windows Socket library for low-level UDP socket networking
if(WIN32)
    target_link_libraries(low_latency_pipeline PRIVATE ws2_32)
endif()

# Compilation flags optimized for maximum speed (Release build)
if(MSVC)
    target_compile_options(low_latency_pipeline PRIVATE /O2 /Oi /Ot /Gy /GL /std:c++20)
else()
    target_compile_options(low_latency_pipeline PRIVATE -O3 -march=native -flto -std=c++20)
endif()
