/*
 * platform_test: pin_current_thread, pin_thread, name_thread.
 *
 *   pin to core 0          ->  affinity mask is exactly {0}, and we're running on 0
 *   core 1000 (not real)   ->  system_error
 *   core >= CPU_SETSIZE    ->  invalid_argument
 *   pin_thread(t, 0)       ->  t's affinity mask is exactly {0}
 *   name_thread(t, name)   ->  pthread_getname_np reads it back; "" or 16+ chars -> invalid_argument
 */
#include "platform/thread.hpp"

#include <gtest/gtest.h>

#include <array>
#include <pthread.h>
#include <sched.h>
#include <stdexcept>
#include <stop_token>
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

namespace
{
// a thread that idles until the test is done with it.
std::jthread idle_thread()
{
    return std::jthread{[](std::stop_token stop) {
        while (!stop.stop_requested())
        {
            std::this_thread::yield();
        }
    }};
}
} // namespace

TEST(PinThread, PinsAnotherThreadToOneCore)
{
    std::jthread thread = idle_thread();
    pin_thread(thread, 0);

    cpu_set_t cores;
    CPU_ZERO(&cores);
    ASSERT_EQ(::pthread_getaffinity_np(thread.native_handle(), sizeof(cores), &cores), 0);
    EXPECT_EQ(CPU_COUNT(&cores), 1);
    EXPECT_TRUE(CPU_ISSET(0, &cores));
}

TEST(PinThread, MissingCoreThrows)
{
    std::jthread thread = idle_thread();
    EXPECT_THROW(pin_thread(thread, 1000), std::system_error);
    EXPECT_THROW(pin_thread(thread, CPU_SETSIZE), std::invalid_argument);
}

TEST(NameThread, NameReadsBack)
{
    std::jthread thread = idle_thread();
    name_thread(thread, "HOT_LOOP_THREAD");

    std::array<char, 16> name{};
    ASSERT_EQ(::pthread_getname_np(thread.native_handle(), name.data(), name.size()), 0);
    EXPECT_EQ(std::string{name.data()}, "HOT_LOOP_THREAD");
}

TEST(NameThread, EmptyOrTooLongThrows)
{
    std::jthread thread = idle_thread();
    EXPECT_THROW(name_thread(thread, ""), std::invalid_argument);
    EXPECT_THROW(name_thread(thread, "SIXTEEN_CHARS_XX"), std::invalid_argument);
}
