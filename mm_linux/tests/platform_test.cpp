/*
 * platform_test: pin_current_thread, name_current_thread.
 *
 *   pin to core 0          ->  affinity mask is exactly {0}, and we're running on 0
 *   core 1000 (not real)   ->  system_error
 *   core >= CPU_SETSIZE    ->  invalid_argument
 *   name_current_thread    ->  pthread_getname_np reads it back; 16+ chars -> system_error (Linux refuses)
 *                              (run on a fresh thread, so the test process keeps its own name)
 */
#include "platform/thread.hpp"

#include <gtest/gtest.h>

#include <array>
#include <pthread.h>
#include <sched.h>
#include <stdexcept>
#include <string>
#include <system_error>
#include <thread>

using namespace mm::platform;

TEST(PinCurrentThread, PinsToOneCore)
{
    pin_current_thread(0);

    cpu_set_t cores;
    CPU_ZERO(&cores);
    ASSERT_EQ(::pthread_getaffinity_np(::pthread_self(), sizeof(cores), &cores), 0);
    EXPECT_EQ(CPU_COUNT(&cores), 1);
    EXPECT_TRUE(CPU_ISSET(0, &cores));
    EXPECT_EQ(::sched_getcpu(), 0);
}

TEST(PinCurrentThread, MissingCoreThrows)
{
    EXPECT_THROW(pin_current_thread(1000), std::system_error);
}

TEST(PinCurrentThread, CoreOutOfRangeThrows)
{
    EXPECT_THROW(pin_current_thread(CPU_SETSIZE), std::invalid_argument);
}

TEST(NameCurrentThread, NameReadsBack)
{
    std::string  name;
    std::jthread thread{[&name] {
        name_current_thread("HOT_LOOP_THREAD");
        std::array<char, 16> buffer{};
        ::pthread_getname_np(::pthread_self(), buffer.data(), buffer.size());
        name = buffer.data();
    }};
    thread.join();
    EXPECT_EQ(name, "HOT_LOOP_THREAD");
}

TEST(NameCurrentThread, TooLongThrows)
{
    bool         threw = false;
    std::jthread thread{[&threw] {
        try
        {
            name_current_thread("SIXTEEN_CHARS_XX");
        }
        catch (const std::system_error&)
        {
            threw = true;
        }
    }};
    thread.join();
    EXPECT_TRUE(threw);
}
