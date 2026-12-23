/*
 * platform/thread: pin_current_thread, name_current_thread.
 *
 *   core >= CPU_SETSIZE  ->  throw invalid_argument (CPU_SET would write out of bounds)
 *   cpu_set_t = { core }  ->  pthread_setaffinity_np(handle, set)
 *                               |
 *                               +-- 0      -> pinned
 *                               +-- error  -> throw system_error
 *
 *   pthread_setname_np(handle, name)  ->  error -> throw system_error
 *                                         (ERANGE: over 15 chars; Linux keeps 16 bytes including the '\0')
 *
 * Both pass pthread_self() (the calling thread's pthread_t). The pthread_* calls
 * return the error code itself (they do not set errno).
 */
#include "platform/thread.hpp"

#include <pthread.h>
#include <sched.h>
#include <stdexcept>
#include <string>
#include <system_error>

namespace mm::platform
{
namespace
{
// pthread_t - linux id for a thread
void pin(pthread_t handle, unsigned core)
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


    // assign core bitmask to kernel. setaffinity_np also dictates what core the thread can run on.
    int error = ::pthread_setaffinity_np(handle, sizeof(cores), &cores);
    if (error != 0)
    {
        throw std::system_error(error, std::generic_category(),
                                "pthread_setaffinity_np (core " + std::to_string(core) + "; check nproc)");
    }
}
}

void pin_current_thread(unsigned core)
{
    pin(::pthread_self(), core);
}

void name_current_thread(std::string_view name)
{
    
    // copy chars from string_view into string & then c_str just returns a
    // char pointer (char*) to the start of the string, needed for the pthread_setname_np in C.
    std::string terminated{name};
    int         error = ::pthread_setname_np(::pthread_self(), terminated.c_str());
    if (error != 0)
    {
        throw std::system_error(error, std::generic_category(), "pthread_setname_np (" + terminated + ")");
    }
}
} // namespace mm::platform
