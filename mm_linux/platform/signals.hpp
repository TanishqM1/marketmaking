/*
 * platform/signals: how main receives Ctrl-C (SIGINT) and kill (SIGTERM) without a
 * signal handler (startup / shutdown only, may throw).
 *
 *   stop_signals = make_stop_signal_set()   {SIGINT, SIGTERM}
 *   block_signals(stop_signals)             before any thread exists: the signals wait as
 *        |                                  "pending" instead of killing the process, and
 *        |                                  threads created later inherit the block
 *   ... threads run ...
 *   wait_for_stop_signal(stop_signals)      sleep (no CPU) until one is pending, take it,
 *                                           then unblock: a second Ctrl-C kills the process
 *                                           if shutting down hangs
 *
 * Blocking first means a hot thread is never interrupted for a signal (the kernel only
 * delivers a process signal to a thread that doesn't block it), and a Ctrl-C during
 * setup is handled at wait_for_stop_signal instead of killing a half-built process.
 *
 * sigset_t is a bitmap with one bit per signal number. block_signals and
 * wait_for_stop_signal throw std::system_error if Linux refuses.
 */
#pragma once

#include <csignal>

namespace mm::platform
{
    // C++ inherit dataset that keeps a bitmap representing different
    // signals to check throughout the lifetime of the process
sigset_t make_stop_signal_set();

void block_signals(const sigset_t& signals);

void wait_for_stop_signal(const sigset_t& stop_signals);
} // namespace mm::platform
