/*
 * platform_test: pin_current_thread, name_current_thread.
 *
 *   pin to core 0          ->  affinity mask is exactly {0}, and we're running on 0
 *   core 1000 (not real)   ->  system_error
 *   core >= CPU_SETSIZE    ->  invalid_argument
 *   name_current_thread    ->  pthread_getname_np reads it back; 16+ chars -> system_error (Linux refuses)
 *                              (run on a fresh thread, so the test process keeps its own name)
 *   make_stop_signal_set   ->  exactly SIGINT and SIGTERM
 *   block, then SIGINT / SIGTERM sent to the thread  ->  pending, not delivered;
 *       wait_for_stop_signal takes it (nothing pending after) and unblocks them
 *       (run on a fresh thread: the signal mask is per thread)
 */
#include "platform/signals.hpp"
#include "platform/thread.hpp"

#include <gtest/gtest.h>

#include <array>
#include <csignal>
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

TEST(StopSignals, SetIsSigintAndSigterm)
{
    sigset_t stop_signals = make_stop_signal_set();
    EXPECT_EQ(sigismember(&stop_signals, SIGINT), 1);
    EXPECT_EQ(sigismember(&stop_signals, SIGTERM), 1);
    EXPECT_EQ(sigismember(&stop_signals, SIGHUP), 0);
    EXPECT_EQ(sigismember(&stop_signals, SIGKILL), 0);
}

namespace
{
struct SignalSeen
{
    bool pending_before_wait{false};
    bool pending_after_wait{true};
    bool blocked_after_wait{true};
};

// on a fresh thread: block the stop signals, send `signal` to this thread, wait for it.
SignalSeen block_send_and_wait(int signal)
{
    SignalSeen   seen;
    std::jthread thread{[&seen, signal] {
        sigset_t stop_signals = make_stop_signal_set();
        block_signals(stop_signals);
        ::pthread_kill(::pthread_self(), signal);

        sigset_t pending;
        sigpending(&pending);
        seen.pending_before_wait = sigismember(&pending, signal) == 1;

        wait_for_stop_signal(stop_signals);

        sigpending(&pending);
        seen.pending_after_wait = sigismember(&pending, signal) == 1;
        sigset_t blocked;
        ::pthread_sigmask(SIG_BLOCK, nullptr, &blocked);
        seen.blocked_after_wait = sigismember(&blocked, signal) == 1;
    }};
    thread.join();
    return seen;
}
} // namespace

TEST(StopSignals, SigintWaitsUntilTakenThenUnblocks)
{
    SignalSeen seen = block_send_and_wait(SIGINT);
    EXPECT_TRUE(seen.pending_before_wait);
    EXPECT_FALSE(seen.pending_after_wait);
    EXPECT_FALSE(seen.blocked_after_wait);
}

TEST(StopSignals, SigtermWaitsUntilTakenThenUnblocks)
{
    SignalSeen seen = block_send_and_wait(SIGTERM);
    EXPECT_TRUE(seen.pending_before_wait);
    EXPECT_FALSE(seen.pending_after_wait);
    EXPECT_FALSE(seen.blocked_after_wait);
}
