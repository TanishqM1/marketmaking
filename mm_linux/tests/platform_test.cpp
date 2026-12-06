/*
 * platform_test: pin_current_thread.
 *
 *   pin to core 0          ->  affinity mask is exactly {0}, and we're running on 0
 *   core 1000 (not real)   ->  system_error
 *   core >= CPU_SETSIZE    ->  invalid_argument
 */
#include "platform/thread.hpp"

#include <gtest/gtest.h>

#include <pthread.h>
#include <sched.h>
#include <stdexcept>
#include <system_error>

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
