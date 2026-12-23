/*
 * platform/thread: pin a thread to one CPU core and name it (startup only, may throw).
 *
 *   pin_current_thread(1)          ->  Linux will only ever run the calling thread on core 1
 *   pin_thread(io, 2)              ->  the same, for another thread (main pins its workers)
 *   name_thread(io, "IO_THREAD")   ->  shows in top -H, ps -L, perf and gdb (15 chars max)
 *
 * Pinning keeps the hot thread on one core, so its caches and TLB stay warm and
 * the scheduler never moves it mid-loop. It does NOT stop the OS from running
 * other work on that core too; that is core isolation (isolcpus): #35.
 *
 * pin_thread throws like pin_current_thread. name_thread throws std::system_error if
 * Linux refuses (e.g. the name is longer than 15 chars).
 */
#pragma once

#include <string_view>
#include <thread>

namespace mm::platform
{
// throws std::invalid_argument if core is out of range, std::system_error if Linux refuses
// (the core doesn't exist on this machine, check `nproc`, or isn't allowed).

// because the main thread is not created as a jthread, creating
// this just so we can pin it to the desired core.
void pin_current_thread(unsigned core);

// once we create jthreads, since we can identify them, we can pin
// them by specifying (thread, core) pairs.
void pin_thread(std::jthread& thread, unsigned core);

// literally just for testing, benchamrking, etc. so the cores are identifiable with the same names
void name_thread(std::jthread& thread, std::string_view name);
} // namespace mm::platform
