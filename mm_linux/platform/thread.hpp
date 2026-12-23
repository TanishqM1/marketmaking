/*
 * platform/thread: pin a thread to one CPU core and name it (startup only, may throw).
 *
 *   pin_current_thread(1)              ->  Linux will only ever run the calling thread on core 1
 *   name_current_thread("IO_THREAD")   ->  shows in top -H, ps -L, perf and gdb (15 chars max)
 *
 * Both act on the calling thread: main pins itself, and each worker pins and names
 * itself as its first step (pipeline/).
 *
 * Pinning keeps the hot thread on one core, so its caches and TLB stay warm and
 * the scheduler never moves it mid-loop. It does NOT stop the OS from running
 * other work on that core too; that is core isolation (isolcpus): #35.
 *
 * name_current_thread throws std::system_error if Linux refuses (e.g. the name is
 * longer than 15 chars).
 */
#pragma once

#include <string_view>

namespace mm::platform
{
// throws std::invalid_argument if core is out of range, std::system_error if Linux refuses
// (the core doesn't exist on this machine, check `nproc`, or isn't allowed).

// because the main thread is not created as a jthread, creating
// this just so we can pin it to the desired core.
void pin_current_thread(unsigned core);

// literally just for testing, benchamrking, etc. so the cores are identifiable with the same names
void name_current_thread(std::string_view name);
} // namespace mm::platform
