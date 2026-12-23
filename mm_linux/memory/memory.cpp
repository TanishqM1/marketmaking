/*
 * memory: HugePageRegion, lock_all_memory.
 *
 *   HugePageRegion(size)
 *        |
 *        +-- size == 0 or not a multiple of 1 GB ..... throw invalid_argument
 *        +-- mmap(MAP_HUGETLB | MAP_HUGE_1GB | MAP_POPULATE)
 *        |       no reserved pages left .............. throw system_error
 *        +-- MAP_POPULATE faults every page in now, so nothing is touched by hand
 *
 *   HugepageAllocator(memory): a bump allocator over a span (the hugepage), startup only.
 *        memory not on a cache line, or not whole lines ... throw invalid_argument
 *        allocate_memory(bytes)  hand out the next `bytes`, move the start past them
 *                                bytes not whole cache lines .... throw invalid_argument
 *                                bytes > what's left ............ throw length_error
 *        construct<T>(args...)   build a T in the next piece and return it: for the objects the
 *                                hot threads read on every packet (the ring's head / tail, the
 *                                market's tables), so they sit on the hugepage, not main's stack.
 *                                starts on max(alignof(T), kFalseSharingAlign) and takes whole
 *                                kFalseSharingAlign (128 B) blocks, so no other object shares its
 *                                lines on any machine. T must be trivially destructible:
 *                                nothing here is destroyed, the region goes away with the mapping.
 *
 *        [ ring slots | PacketRing | Market | traded bitmap | locate table | books | book 0 map, pool, levels | ... | ...free... ]
 *          each piece is one allocate_memory() or construct() call, in that order. every piece is
 *          whole cache lines, so each one starts on a line and there are no gaps between them.
 *
 *   lock_all_memory():  mlockall(MCL_CURRENT | MCL_FUTURE)
 *        MCL_CURRENT  lock + fault in everything mapped now
 *        MCL_FUTURE   lock + populate every later mapping as it is created
 */
#include "memory/memory.hpp"

#include "platform/platform.hpp"

#include <cerrno>
#include <cstdint>
#include <linux/mman.h>
#include <stdexcept>
#include <string>
#include <sys/mman.h>
#include <system_error>

namespace mm::memory
{
HugePageRegion::HugePageRegion(std::size_t size)
{
    // size must be a whole number of 1 GB hugepages
    if (size == 0 || size % ONE_GB != 0)
    {
        throw std::invalid_argument("hugepage region size must be a non-zero multiple of 1 GB");
    }

    // initializing the hugepage! some things to remember in `mmap` params. mmap is the syscall that asks the kernel to give
    // our process a range of memory (the flags below make it hugepages).
    
    // - nullptr: tells OS to pick wherever there is room for the hugepage. (we don't care where)
    // - size: function input size, which we will call with 1GB.
    // - PROT_READ/PROT_WRITE: signaling we may read & write it.
    // flags:
    // MAP_ANONYMOUS: specifies we just want to map and return memory (not a file or anything).
    // MAP_PRIVATE: private to THIS process.
    // MAP_HUGETLB: back it with hugepages. (important! fewer, bigger pages, so one TLB entry covers more memory.)
    // MAP_HUGE_1GB: specifies 1GB (default hugepage size is 2MB)
    // MAP_POPULATE: flag to prefault it (the mapping),

    // - fd (-1): file to map (none in our case)
    // offset (0): where to start in the file (we dont have one in our case).
    void* address = ::mmap(nullptr, size, PROT_READ | PROT_WRITE,
                           MAP_PRIVATE | MAP_ANONYMOUS | MAP_HUGETLB | MAP_HUGE_1GB | MAP_POPULATE,
                           -1, 0);
    // MAP_FAILED constant returned when mmap fails.
    if (address == MAP_FAILED)
    {
        throw std::system_error(errno, std::generic_category(),
                                "mmap 1 GB hugepages (reserve them: scripts/setup_ubuntu.sh)");
    }

    // getting a pointer to the virtual address of the first byte of the RAM where the hugepage is allocated.
    // "m_" is naming convention for member variables.
    m_data = static_cast<std::byte*>(address);
    m_size = size;
}

// destructor, when the object is out of scope, this will be called.
// (delete is only needed on objects that are called using the 'new' keyword).
HugePageRegion::~HugePageRegion()
{
    if (m_data != nullptr)
    {
        ::munmap(m_data, m_size);
    }
}

// return pointer to start of data, as well as total size by invoking the bytes() function.
std::span<std::byte> HugePageRegion::bytes() noexcept
{
    return {m_data, m_size};
}

// constructor, initialize with m_free with start of memory reference.
HugepageAllocator::HugepageAllocator(std::span<std::byte> memory) : m_free{memory}
{
    // if start of the data is not aligned, or the amount of data is not a perfect cache aligned amount, throw error.
    if (reinterpret_cast<std::uintptr_t>(memory.data()) % kCacheLine != 0 || memory.size() % kCacheLine != 0)
    {
        throw std::invalid_argument("allocator memory must start on a cache line and be whole cache lines");
    }
}

std::span<std::byte> HugepageAllocator::allocate_memory(std::size_t bytes)
{
    // if requested amount is not cache-line alignable.
    if (bytes % kCacheLine != 0)
    {
        throw std::invalid_argument("allocate_memory: " + std::to_string(bytes) + " bytes is not a whole number of " +
                                    std::to_string(kCacheLine) + "-byte cache lines");
    }
    // if too much is requested.
    if (bytes > m_free.size())
    {
        throw std::length_error("hugepage region out of room: asked for " + std::to_string(bytes) + " bytes, " +
                                std::to_string(m_free.size()) + " left");
    }
    // get the required # of bytes (Reference), subtraact it from m_free, then return the span of those bytes
    std::span<std::byte> piece = m_free.first(bytes);
    m_free                     = m_free.subspan(bytes);
    return piece;
}

// mlockall is the syscall that tells kernel to avoid swapping memory out of RAM. this is memory locking.
// memory locking: memory is NOT swapped to disk
// memory pinning: memory stays in the same PHYSICAL address.
void lock_all_memory()
{
    // MCL_CURRENT: lock all the CURRENT mapped memory
    // MCL_FUTURE: lock all memory mapped LATER
    if (::mlockall(MCL_CURRENT | MCL_FUTURE) != 0) // 0 == success
    {
        throw std::system_error(errno, std::generic_category(), "mlockall (check: ulimit -l)");
    }
}
} // namespace mm::memory

// error category for mlockall.
// ┌────────┬─────────────────────────────────────────────────────────┬────────────────────────────────────────────┐
// │ errno  │                          Cause                          │                    Fix                     │
// ├────────┼─────────────────────────────────────────────────────────┼────────────────────────────────────────────┤
// │ ENOMEM │ locking would go over the memory lock limit (ulimit -l) │ setup_ubuntu.sh sets memlock to unlimited  │
// ├────────┼─────────────────────────────────────────────────────────┼────────────────────────────────────────────┤
// │ EPERM  │ not allowed to lock memory                              │ same fix, or run with the right privileges │
// └────────┴─────────────────────────────────────────────────────────┴────────────────────────────────────────────┘
