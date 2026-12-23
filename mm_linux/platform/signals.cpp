/*
 * platform/signals: make_stop_signal_set, block_signals, wait_for_stop_signal.
 *
 *   sigemptyset / sigaddset                   all bits 0, then set SIGINT's and SIGTERM's
 *   pthread_sigmask(SIG_BLOCK, set)           add them to the calling thread's blocked mask
 *   sigwait(set, &signal)                     sleep until one of them is pending, consume it
 *   pthread_sigmask(SIG_UNBLOCK, set)         remove them again (default action: terminate)
 *
 * pthread_sigmask and sigwait return the error code itself (they do not set errno).
 */
#include "platform/signals.hpp"

#include <pthread.h>
#include <system_error>

namespace mm::platform
{
sigset_t make_stop_signal_set()
{
    sigset_t stop_signals;
    sigemptyset(&stop_signals);
    sigaddset(&stop_signals, SIGINT);
    sigaddset(&stop_signals, SIGTERM);
    return stop_signals;
}

// sets blocking signals, meaning `kill` does NOT end the process. (neede for setup)

void block_signals(const sigset_t& signals)
{
    int error = ::pthread_sigmask(SIG_BLOCK, &signals, nullptr);
    if (error != 0)
    {
        throw std::system_error(error, std::generic_category(), "pthread_sigmask (block)");
    }
}

// puts main thread to sleep, and actually waits for stop signals. once they are triggered, now it WILL kill the process.
void wait_for_stop_signal(const sigset_t& stop_signals)
{
    int received_signal = 0;
    int error           = ::sigwait(&stop_signals, &received_signal);
    if (error != 0)
    {
        throw std::system_error(error, std::generic_category(), "sigwait");
    }
    error = ::pthread_sigmask(SIG_UNBLOCK, &stop_signals, nullptr);
    if (error != 0)
    {
        throw std::system_error(error, std::generic_category(), "pthread_sigmask (unblock)");
    }
}
} // namespace mm::platform
