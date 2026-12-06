/*
 * platform/thread: pin the calling thread to one CPU core (startup only, may throw).
 *
 *   pin_current_thread(1)  ->  Linux will only ever run this thread on core 1
 *
 * Pinning keeps the hot thread on one core, so its caches and TLB stay warm and
 * the scheduler never moves it mid-loop. It does NOT stop the OS from running
 * other work on that core too; that is core isolation (isolcpus): #35.
 */
#pragma once

namespace mm::platform
{
// throws std::invalid_argument if core is out of range, std::system_error if Linux refuses
// (the core doesn't exist on this machine, check `nproc`, or isn't allowed).
void pin_current_thread(unsigned core);
} // namespace mm::platform
