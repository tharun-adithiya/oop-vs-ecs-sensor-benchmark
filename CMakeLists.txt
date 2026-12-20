cmake_minimum_required(VERSION 3.20)
project(SensorLayoutBenchmark VERSION 1.1.0 LANGUAGES CXX)

set(CMAKE_CXX_STANDARD 20)
set(CMAKE_CXX_STANDARD_REQUIRED ON)
set(CMAKE_CXX_EXTENSIONS OFF)

option(BUILD_ROS_NODE "Build ROS 2 node targets (requires sourced ROS 2 environment)" OFF)

# Fetch EnTT (header-only sparse-set ECS)
include(FetchContent)
FetchContent_Declare(
    entt
    GIT_REPOSITORY https://github.com/skypjack/entt.git
    GIT_TAG        v3.14.0
)
FetchContent_MakeAvailable(entt)

# Prefer system yaml-cpp; fall back to FetchContent if unavailable
find_package(yaml-cpp CONFIG QUIET)
if(NOT yaml-cpp_FOUND)
    FetchContent_Declare(
        yaml-cpp
        GIT_REPOSITORY https://github.com/jbeder/yaml-cpp.git
        GIT_TAG        0.8.0
    )
    FetchContent_MakeAvailable(yaml-cpp)
endif()

# Compiler flags: -O3 -march=native -g for release benchmarking and perf/DWARF symbols
if(NOT CMAKE_BUILD_TYPE)
    set(CMAKE_BUILD_TYPE Release)
endif()

set(CMAKE_CXX_FLAGS_RELEASE "-O3 -march=native -g -DNDEBUG -fno-omit-frame-pointer")

# Reusable transport-agnostic core library (no ROS dependency, no global operator new)
add_library(sensor_core STATIC
    src/CanReplay.cpp
    src/SignalTable.cpp
    src/SyntheticSource.cpp
    src/OopPipelines.cpp
    src/EcsPipeline.cpp
    src/Verification.cpp
)

target_include_directories(sensor_core PUBLIC ${CMAKE_CURRENT_SOURCE_DIR}/include)
target_link_libraries(sensor_core PUBLIC EnTT::EnTT yaml-cpp::yaml-cpp)
target_compile_options(sensor_core PRIVATE -Wall -Wextra -Wpedantic)

# Benchmark executable (owns global operator new allocation counter)
add_executable(sensor_bench src/main.cpp)
target_link_libraries(sensor_bench PRIVATE sensor_core)
target_compile_options(sensor_bench PRIVATE -Wall -Wextra -Wpedantic)

include(CTest)
if(BUILD_TESTING)
    add_executable(test_equivalence tests/test_equivalence.cpp)
    target_link_libraries(test_equivalence PRIVATE sensor_core)
    target_compile_options(test_equivalence PRIVATE -Wall -Wextra -Wpedantic)
    add_test(NAME equivalence_check COMMAND test_equivalence)

    add_executable(test_signal_table tests/test_signal_table.cpp)
    target_link_libraries(test_signal_table PRIVATE sensor_core)
    target_compile_definitions(test_signal_table PRIVATE BENCH_SOURCE_DIR="${CMAKE_CURRENT_SOURCE_DIR}")
    target_compile_options(test_signal_table PRIVATE -Wall -Wextra -Wpedantic)
    add_test(NAME signal_table_check COMMAND test_signal_table)

    add_executable(test_frame_sources tests/test_frame_sources.cpp)
    target_link_libraries(test_frame_sources PRIVATE sensor_core)
    target_compile_options(test_frame_sources PRIVATE -Wall -Wextra -Wpedantic)
    add_test(NAME frame_sources_check COMMAND test_frame_sources)
endif()

if(BUILD_ROS_NODE)
    message(STATUS "BUILD_ROS_NODE=ON: ROS 2 node targets will be enabled in Phase 4.")
endif()
