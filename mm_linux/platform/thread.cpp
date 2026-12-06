/*
 * platform/thread: pin_current_thread implementation.
 *
 *   core >= CPU_SETSIZE  ->  throw invalid_argument (CPU_SET would write out of bounds)
 *   cpu_set_t = { core }  ->  pthread_setaffinity_np(pthread_self(), set)
 *                               |
 *                               +-- 0      -> pinned
 *                               +-- error  -> throw system_error
 *
 * pthread_setaffinity_np returns the error code itself (it does not set errno).
 */
#include "platform/thread.hpp"

#include <pthread.h>
#include <sched.h>
#include <stdexcept>
#include <string>
#include <system_error>

namespace mm::platform
{
void pin_current_thread(unsigned core)
{
    if (core >= CPU_SETSIZE)
    {
        throw std::invalid_argument("core " + std::to_string(core) + " is past CPU_SETSIZE");
    }

    // glibc linux C library. 
    // cores may be: [0,0,0,0,0,0,0]
    // then becomes: [0,1,0,0,0,0,0]

    // bitmask with one bit per available core.
    cpu_set_t cores;
    // set all bits to 0 (start with NO cores allowed)
    CPU_ZERO(&cores);
    // sets "core" (number) to 1
    CPU_SET(core, &cores);


    // assign core bitmask to kernel 
    int error = ::pthread_setaffinity_np(::pthread_self(), sizeof(cores), &cores);
    if (error != 0)
    {
        throw std::system_error(error, std::generic_category(),
                                "pthread_setaffinity_np (core " + std::to_string(core) + "; check nproc)");
    }
}
} // namespace mm::platform
