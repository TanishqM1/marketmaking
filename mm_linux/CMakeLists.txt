cmake_minimum_required(VERSION 3.28)
project(marketmaking LANGUAGES CXX)

set(CMAKE_CXX_STANDARD 23)
set(CMAKE_CXX_STANDARD_REQUIRED ON)
set(CMAKE_CXX_EXTENSIONS OFF)
set(CMAKE_EXPORT_COMPILE_COMMANDS ON)

add_compile_options(-Wall -Wextra -Wpedantic)

add_library(input input/input.cpp)
target_include_directories(input PUBLIC ${CMAKE_CURRENT_SOURCE_DIR})

add_library(itch itch/itch.cpp)
target_include_directories(itch PUBLIC ${CMAKE_CURRENT_SOURCE_DIR})

add_library(memory memory/memory.cpp)
target_include_directories(memory PUBLIC ${CMAKE_CURRENT_SOURCE_DIR})

add_executable(mm main/main.cpp)
target_link_libraries(mm PRIVATE input itch memory)
target_link_options(mm PRIVATE -Wl,-z,now)

enable_testing()
find_package(GTest REQUIRED)
include(GoogleTest)

add_executable(itch_test tests/itch_test.cpp)
target_link_libraries(itch_test PRIVATE itch GTest::gtest_main)
gtest_discover_tests(itch_test)

add_executable(memory_test tests/memory_test.cpp)
target_link_libraries(memory_test PRIVATE memory GTest::gtest_main)
gtest_discover_tests(memory_test)
