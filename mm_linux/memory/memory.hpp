// USE TEMPLATES when a value is known at compile time AND:
//   - the language requires it (stack array sizes), or
//   - it makes hot-path code faster (constants, no virtual calls).

#pragma once

#include "platform/platform.hpp"

#include <algorithm>
#include <cstddef>
#include <cstdint>
#include <memory>
#include <span>
#include <type_traits>
#include <utility>

namespace mm::memory
{
  // compile time constant for 1GB (1,073,741,824 bytes)
  // number of bytes mapped in each page.
inline constexpr std::size_t ONE_GB = std::size_t{1} << 30;

class HugePageRegion
{
  public:
  // constructor, how we intend of using this class. call it with a size (# of bytes)
  // destructor
    explicit HugePageRegion(std::size_t size);
    ~HugePageRegion();

    // this code prevents a copy of the 'HugePageRegion' being built anywhere and prematurely calling 'munmap'.
    // This may occur if we create 'HugePageRegion hot{ONE_GB};', and then 'HugePageRegion other = hot'. When one of them goes out of scope,
    // it will call 'munmap' on the block of memory, and the active ptr will have unpredictable behaviour.

    // the way these constructors are built, we do NOT want this object to be created that way (in this case, the COPY functionality
    // for objects). So if we TRY to do it, we say "this is DELETED!" and the compiler throws an error.
    HugePageRegion(const HugePageRegion&)            = delete;
    HugePageRegion& operator=(const HugePageRegion&) = delete;

    // function that returns the <ptr, # of bytes> for our mapped memory!!! (m_data and m_size), maps to the 1GB!
    [[nodiscard]] std::span<std::byte> bytes() noexcept;

  private:
  // address + size of the mapping (set by the constructor, used by bytes() and the destructor)
    std::byte*  m_data{nullptr};
    std::size_t m_size{0};
};

class HugepageAllocator
{
  public:
  // initialize class with the whole region it hands out from (<ptr to start, size>, e.g. the 1GB hugepage)
    explicit HugepageAllocator(std::span<std::byte> memory);

    // allocate_memory assigns memory (returns <ptr to start of the new piece (cache-aligned), length of that piece (= bytes)>)
    // bytes must be a whole number of cache lines (a multiple of kCacheLine).
    // remaining() returns the bytes left in the hugepages region.
    [[nodiscard]] std::span<std::byte> allocate_memory(std::size_t bytes);
    [[nodiscard]] std::size_t          remaining() const noexcept { return m_free.size(); }

    // requires 1 class 'T", then any # (0 or more) of constructor arguments, of any type.
    // function creates a new "T" object, and returns reference to it.
    template <class T, class... Args>
    [[nodiscard]] T& construct(Args&&... args)
    {
      // resolves to FALSE if class "T" has a destructor that will run.
        static_assert(std::is_trivially_destructible_v<T>, "nothing in the region is destroyed: it goes away with the mapping");
        // get pointer to start of free data, skip ahead to the alignment of "T" (at least kFalseSharingAlign).
        constexpr std::size_t alignment = std::max(alignof(T), kFalseSharingAlign);
        std::size_t misalignment = reinterpret_cast<std::uintptr_t>(m_free.data()) % alignment;
        if (misalignment != 0)
        {
            (void)allocate_memory(alignment - misalignment);
        }
        // rounds up to nearest multiple of "kFalseSharingAlign", so we start objects
        // on a new cache line pair, stopping false sharing.
        std::size_t bytes = round_up(sizeof(T), kFalseSharingAlign);

        // returning a reference
        // to do this, we need a ptr to the beginning of the free memory, for the "T" class.

        // into construct_at, we pass in a type "T" pointer of the start of memory, where we allocate
        // memory the size of T.
        return *std::construct_at(reinterpret_cast<T*>(allocate_memory(bytes).data()), std::forward<Args>(args)...);
    }

  private:
  // m_free is <ptr to start of free data, total remaining free data>.
    std::span<std::byte> m_free;
};

// memory locking on startup
void lock_all_memory();
} // namespace mm::memory
