cmake_minimum_required(VERSION 3.20)
project(SensorLayoutBenchmark VERSION 1.0.0 LANGUAGES CXX)

set(CMAKE_CXX_STANDARD 20)
set(CMAKE_CXX_STANDARD_REQUIRED ON)
set(CMAKE_CXX_EXTENSIONS OFF)

# Fetch EnTT (header-only sparse-set ECS)
include(FetchContent)
FetchContent_Declare(
    entt
    GIT_REPOSITORY https://github.com/skypjack/entt.git
    GIT_TAG        v3.14.0
)
FetchContent_MakeAvailable(entt)

# Compiler flags: -O3 -march=native for release benchmarking, frame pointers kept for Linux perf
if(NOT CMAKE_BUILD_TYPE)
    set(CMAKE_BUILD_TYPE Release)
endif()

add_compile_options(-Wall -Wextra -Wpedantic)
set(CMAKE_CXX_FLAGS_RELEASE "-O3 -march=native -DNDEBUG -fno-omit-frame-pointer")

add_executable(sensor_bench
    src/main.cpp
    src/CanReplay.cpp
    src/OopPipelines.cpp
    src/EcsPipeline.cpp
)

target_include_directories(sensor_bench PRIVATE include)
target_link_libraries(sensor_bench PRIVATE EnTT::EnTT)
