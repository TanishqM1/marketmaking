cmake_minimum_required(VERSION 3.28)
project(marketmaking LANGUAGES CXX)

set(CMAKE_CXX_STANDARD 23)
set(CMAKE_CXX_STANDARD_REQUIRED ON)
set(CMAKE_CXX_EXTENSIONS OFF)
set(CMAKE_EXPORT_COMPILE_COMMANDS ON)

# a plain `cmake -S . -B build` would otherwise build at -O0.
if(NOT CMAKE_BUILD_TYPE AND NOT CMAKE_CONFIGURATION_TYPES)
    set(CMAKE_BUILD_TYPE Release CACHE STRING "Debug, Release, RelWithDebInfo" FORCE)
endif()

# binaries are compiled per machine and never copied between them, so tune for this CPU.
option(MM_NATIVE "tune for the build machine's CPU (-mcpu / -march=native)" ON)
if(MM_NATIVE)
    if(CMAKE_SYSTEM_PROCESSOR MATCHES "aarch64|arm64")
        add_compile_options(-mcpu=native)
    else()
        add_compile_options(-march=native)
    endif()
endif()

# link-time optimisation: lets hot_loop -> process_packet inline across files. Off by default (slower builds).
option(MM_LTO "link-time optimisation for Release builds" OFF)
if(MM_LTO)
    include(CheckIPOSupported)
    check_ipo_supported()
    set(CMAKE_INTERPROCEDURAL_OPTIMIZATION_RELEASE ON)
endif()

add_compile_options(-Wall -Wextra -Wpedantic)

# kCacheLine (platform/platform.hpp) defaults to 128 on aarch64, 64 otherwise. Override per machine.
set(MM_CACHE_LINE "" CACHE STRING "override kCacheLine in bytes (e.g. 64)")
if(MM_CACHE_LINE)
    add_compile_definitions(MM_CACHE_LINE=${MM_CACHE_LINE})
endif()

add_library(input input/input.cpp input/io_loop.cpp)
target_include_directories(input PUBLIC ${CMAKE_CURRENT_SOURCE_DIR})
target_link_libraries(input PUBLIC ring)

add_library(itch itch/itch.cpp)
target_include_directories(itch PUBLIC ${CMAKE_CURRENT_SOURCE_DIR})
target_link_libraries(itch PUBLIC book)

add_library(memory memory/memory.cpp)
target_include_directories(memory PUBLIC ${CMAKE_CURRENT_SOURCE_DIR})

add_library(book book/book.cpp book/market.cpp book/order_map.cpp)
target_include_directories(book PUBLIC ${CMAKE_CURRENT_SOURCE_DIR})
target_link_libraries(book PUBLIC memory)

add_library(ring ring/ring.cpp)
target_include_directories(ring PUBLIC ${CMAKE_CURRENT_SOURCE_DIR})

find_package(Threads REQUIRED)
add_library(platform platform/signals.cpp platform/thread.cpp)
target_include_directories(platform PUBLIC ${CMAKE_CURRENT_SOURCE_DIR})
target_link_libraries(platform PUBLIC Threads::Threads)

add_library(hot hot/hot_loop.cpp)
target_include_directories(hot PUBLIC ${CMAKE_CURRENT_SOURCE_DIR})
target_link_libraries(hot PUBLIC ring itch)

add_library(pipeline pipeline/pipeline.cpp)
target_include_directories(pipeline PUBLIC ${CMAKE_CURRENT_SOURCE_DIR})
target_link_libraries(pipeline PUBLIC hot input platform)

add_executable(mm main/main.cpp)
target_link_libraries(mm PRIVATE book input memory pipeline platform ring)
target_link_options(mm PRIVATE -Wl,-z,now)

enable_testing()
find_package(GTest REQUIRED)
include(GoogleTest)
# list each binary's tests when ctest runs, not at build time: a TSan binary aborts outside
# `setarch -R` (or vm.mmap_rnd_bits=28), and a build must not depend on that.
set(CMAKE_GTEST_DISCOVER_TESTS_DISCOVERY_MODE PRE_TEST)

add_executable(itch_test tests/itch_test.cpp)
target_link_libraries(itch_test PRIVATE itch GTest::gtest_main)
gtest_discover_tests(itch_test)

add_executable(memory_test tests/memory_test.cpp)
target_link_libraries(memory_test PRIVATE memory GTest::gtest_main)
# each HugePageRegion test maps a 1 GB page and only 2 are reserved: never run them side by side (ctest -j).
gtest_discover_tests(memory_test PROPERTIES RESOURCE_LOCK hugepage_1g)

add_executable(ring_test tests/ring_test.cpp)
target_link_libraries(ring_test PRIVATE ring Threads::Threads GTest::gtest_main)
gtest_discover_tests(ring_test)

add_executable(platform_test tests/platform_test.cpp)
target_link_libraries(platform_test PRIVATE platform GTest::gtest_main)
gtest_discover_tests(platform_test)

add_executable(book_test tests/book_test.cpp)
target_link_libraries(book_test PRIVATE book GTest::gtest_main)
gtest_discover_tests(book_test)

add_executable(order_map_test tests/order_map_test.cpp)
target_link_libraries(order_map_test PRIVATE book GTest::gtest_main)
gtest_discover_tests(order_map_test)

add_executable(market_test tests/market_test.cpp)
target_link_libraries(market_test PRIVATE book GTest::gtest_main)
gtest_discover_tests(market_test)

add_executable(input_test tests/input_test.cpp)
target_link_libraries(input_test PRIVATE input Threads::Threads GTest::gtest_main)
gtest_discover_tests(input_test)

add_executable(pipeline_test tests/pipeline_test.cpp)
target_link_libraries(pipeline_test PRIVATE pipeline Threads::Threads GTest::gtest_main)
gtest_discover_tests(pipeline_test)
