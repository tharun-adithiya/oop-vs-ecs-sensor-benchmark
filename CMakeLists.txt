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

execute_process(
    COMMAND git rev-parse HEAD
    WORKING_DIRECTORY ${CMAKE_CURRENT_SOURCE_DIR}
    OUTPUT_VARIABLE BENCH_GIT_COMMIT
    OUTPUT_STRIP_TRAILING_WHITESPACE
    ERROR_QUIET
)
if(NOT BENCH_GIT_COMMIT)
    set(BENCH_GIT_COMMIT "unknown")
endif()

# Reusable transport-agnostic core library (no ROS dependency, no global operator new)
add_library(sensor_core STATIC
    src/CanReplay.cpp
    src/SignalTable.cpp
    src/SyntheticSource.cpp
    src/OopPipelines.cpp
    src/EcsPipeline.cpp
    src/Verification.cpp
    src/Metrics.cpp
    src/PmuRoi.cpp
    src/TraceReplay.cpp
    src/ReplicatedTrace.cpp
)

target_include_directories(sensor_core PUBLIC ${CMAKE_CURRENT_SOURCE_DIR}/include)
target_link_libraries(sensor_core PUBLIC EnTT::EnTT yaml-cpp::yaml-cpp)
target_compile_options(sensor_core PRIVATE -Wall -Wextra -Wpedantic)
target_compile_definitions(sensor_core PRIVATE
    BENCH_COMPILER_VERSION="${CMAKE_CXX_COMPILER_ID} ${CMAKE_CXX_COMPILER_VERSION}"
    BENCH_CMAKE_VERSION="${CMAKE_VERSION}"
    BENCH_ENTT_VERSION="3.14.0"
    BENCH_YAML_CPP_VERSION="${yaml-cpp_VERSION}"
    BENCH_BUILD_TYPE="${CMAKE_BUILD_TYPE}"
    BENCH_CXX_FLAGS="${CMAKE_CXX_FLAGS_RELEASE} ${CMAKE_CXX_FLAGS}"
    BENCH_GIT_COMMIT="${BENCH_GIT_COMMIT}"
)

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
    set_tests_properties(equivalence_check PROPERTIES LABELS "correctness")

    add_test(NAME equivalence_250k_check COMMAND test_equivalence --scale 250000)
    set_tests_properties(equivalence_250k_check PROPERTIES LABELS "correctness")

    add_executable(test_golden_equivalence tests/test_golden_equivalence.cpp)
    target_link_libraries(test_golden_equivalence PRIVATE sensor_core)
    target_compile_options(test_golden_equivalence PRIVATE -Wall -Wextra -Wpedantic)
    add_test(NAME golden_equivalence_check COMMAND test_golden_equivalence)
    set_tests_properties(golden_equivalence_check PROPERTIES LABELS "correctness")

    add_executable(test_signal_table tests/test_signal_table.cpp)
    target_link_libraries(test_signal_table PRIVATE sensor_core)
    target_compile_definitions(test_signal_table PRIVATE BENCH_SOURCE_DIR="${CMAKE_CURRENT_SOURCE_DIR}")
    target_compile_options(test_signal_table PRIVATE -Wall -Wextra -Wpedantic)
    add_test(NAME signal_table_check COMMAND test_signal_table)
    set_tests_properties(signal_table_check PROPERTIES LABELS "correctness")

    add_executable(test_frame_sources tests/test_frame_sources.cpp)
    target_link_libraries(test_frame_sources PRIVATE sensor_core)
    target_compile_options(test_frame_sources PRIVATE -Wall -Wextra -Wpedantic)
    add_test(NAME frame_sources_check COMMAND test_frame_sources)
    set_tests_properties(frame_sources_check PROPERTIES LABELS "correctness")

    add_executable(test_timer_and_metrics tests/test_timer_and_metrics.cpp)
    target_link_libraries(test_timer_and_metrics PRIVATE sensor_core)
    target_compile_options(test_timer_and_metrics PRIVATE -Wall -Wextra -Wpedantic)
    add_test(NAME timer_metrics_check COMMAND test_timer_and_metrics)
    set_tests_properties(timer_metrics_check PROPERTIES LABELS "correctness")

    add_executable(test_layout_report tests/layout_report.cpp)
    target_link_libraries(test_layout_report PRIVATE sensor_core)
    target_compile_options(test_layout_report PRIVATE -Wall -Wextra -Wpedantic)
    add_test(NAME layout_report_check COMMAND test_layout_report)
    set_tests_properties(layout_report_check PROPERTIES LABELS "correctness")

    add_executable(test_trace_codec tests/test_trace_codec.cpp)
    target_link_libraries(test_trace_codec PRIVATE sensor_core)
    target_compile_definitions(test_trace_codec PRIVATE BENCH_SOURCE_DIR="${CMAKE_CURRENT_SOURCE_DIR}")
    target_compile_options(test_trace_codec PRIVATE -Wall -Wextra -Wpedantic)
    add_test(NAME trace_codec_check COMMAND test_trace_codec)
    set_tests_properties(trace_codec_check PROPERTIES LABELS "correctness")

    add_executable(test_trace_window tests/test_trace_window.cpp)
    target_link_libraries(test_trace_window PRIVATE sensor_core)
    target_compile_options(test_trace_window PRIVATE -Wall -Wextra -Wpedantic)
    add_test(NAME trace_window_check COMMAND test_trace_window)
    set_tests_properties(trace_window_check PROPERTIES LABELS "correctness")

    add_executable(test_trace_equivalence tests/test_trace_equivalence.cpp)
    target_link_libraries(test_trace_equivalence PRIVATE sensor_core)
    target_compile_definitions(test_trace_equivalence PRIVATE BENCH_SOURCE_DIR="${CMAKE_CURRENT_SOURCE_DIR}")
    target_compile_options(test_trace_equivalence PRIVATE -Wall -Wextra -Wpedantic)
    add_test(NAME trace_equivalence_check COMMAND test_trace_equivalence)
    set_tests_properties(trace_equivalence_check PROPERTIES LABELS "correctness")

    add_executable(test_replicated_trace tests/test_replicated_trace.cpp)
    target_link_libraries(test_replicated_trace PRIVATE sensor_core)
    target_compile_definitions(test_replicated_trace PRIVATE BENCH_SOURCE_DIR="${CMAKE_CURRENT_SOURCE_DIR}")
    target_compile_options(test_replicated_trace PRIVATE -Wall -Wextra -Wpedantic)
    add_test(NAME replicated_trace_check COMMAND test_replicated_trace)
    add_test(NAME replicated_equivalence_check COMMAND test_replicated_trace equivalence)
    add_test(NAME replicated_large_check COMMAND test_replicated_trace large)
    set_tests_properties(replicated_trace_check replicated_equivalence_check replicated_large_check
        PROPERTIES LABELS "correctness")

    # Python check of the committed trace; skipped when python3 or PyYAML is missing.
    find_package(Python3 COMPONENTS Interpreter QUIET)
    set(SLB_YAML_IMPORT_RC 1)
    if(Python3_Interpreter_FOUND)
        execute_process(COMMAND ${Python3_EXECUTABLE} -c "import yaml"
            RESULT_VARIABLE SLB_YAML_IMPORT_RC OUTPUT_QUIET ERROR_QUIET)
    endif()
    if(SLB_YAML_IMPORT_RC EQUAL 0)
        add_test(NAME trace_file_check
            COMMAND ${Python3_EXECUTABLE} ${CMAKE_CURRENT_SOURCE_DIR}/tests/test_trace_file.py)
        add_test(NAME trace_clean_file_check
            COMMAND ${Python3_EXECUTABLE} ${CMAKE_CURRENT_SOURCE_DIR}/tests/test_trace_file.py --clean)
        set_tests_properties(trace_file_check trace_clean_file_check PROPERTIES LABELS "correctness")
    else()
        message(STATUS "Skipping trace_file_check: python3 with PyYAML not found")
    endif()

    add_test(
        NAME quick_perf_smoke
        COMMAND sensor_bench --quick --mode regime --out ${CMAKE_CURRENT_BINARY_DIR}/quick_smoke.csv
    )
    set_tests_properties(quick_perf_smoke PROPERTIES LABELS "perf")
endif()

if(BUILD_ROS_NODE)
    message(STATUS "BUILD_ROS_NODE=ON: ROS 2 node targets will be enabled in Phase 4.")
endif()
