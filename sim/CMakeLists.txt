# ROS 2 side of the project, separate from the benchmark build:
#   source /opt/ros/lyrical/setup.bash && cmake -S sim -B sim/build && cmake --build sim/build
cmake_minimum_required(VERSION 3.22)
project(slb_sim LANGUAGES CXX)

if(NOT CMAKE_BUILD_TYPE)
    set(CMAKE_BUILD_TYPE Release)
endif()
set(CMAKE_CXX_STANDARD 20)
set(CMAKE_CXX_STANDARD_REQUIRED ON)

find_package(rclcpp REQUIRED)
find_package(nav_msgs REQUIRED)
find_package(rosgraph_msgs REQUIRED)
find_package(sensor_msgs REQUIRED)
find_package(yaml-cpp CONFIG REQUIRED)

add_executable(trace_recorder recorder/trace_recorder.cpp)
target_include_directories(trace_recorder PRIVATE ${CMAKE_CURRENT_SOURCE_DIR}/../include)
target_compile_options(trace_recorder PRIVATE -Wall -Wextra)
target_link_libraries(trace_recorder PRIVATE
    rclcpp::rclcpp ${nav_msgs_TARGETS} ${rosgraph_msgs_TARGETS} ${sensor_msgs_TARGETS} yaml-cpp::yaml-cpp)
