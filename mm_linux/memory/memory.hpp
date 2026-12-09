// USE TEMPLATES when a value is known at compile time AND:
//   - the language requires it (stack array sizes), or
//   - it makes hot-path code faster (constants, no virtual calls).

// in this case, we are using a template for stack_prefaulting because we NEED to. (it's a requirement for known stack-based array sizing).

#pragma once

#include <cstddef>
#include <span>

namespace mm::memory
{
  // compile time constant for 1GB (1,073,741,824 bytes)
  // number of bytes mapped in each page.
inline constexpr std::size_t ONE_GB          = std::size_t{1} << 30;
inline constexpr std::size_t STACK_PAGE_SIZE = 4096;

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

  private:
  // m_free is <ptr to start of free data, total remaining free data>.
    std::span<std::byte> m_free;
};

// memory locking on startup
void lock_all_memory();


// used as "memory::prefault_stack<STACK_PREFAULT_SIZE>();" to specify HOW many bytes we want to prefault on the STACK
// we use a template because in C++, stack-based array allocation sizes should be known at (compile time), which is what tempaltes do,
// they force the memory decisions to be seen at compile time.
// ============== FUNCTION START =================
template <std::size_t BYTES>

// prefaulting the main thread's STACK that is going to be used throughout the ENTIRE program (doing 4MB, although we do NOT anticipate using it all).
// noinline makes sure the function runs in it's OWN stack frame, NOT inlined into the main function where it's called (since it'll be called
// from the main startup). This ensures the stack space is released for reuse, but the pages stay mapped.
[[gnu::noinline]] void prefault_stack() noexcept
{
    // we are making an byte array of size bytes. this claims the stack space, the loop below touches it lol
    std::byte           stack[BYTES];
    // pages is a POINTER to the start of that array (a byte pointer to the FIRST byte))
    // volatile keyword = compiler keyword to ensure compile doesn't skip code (as this code is not seen as "important", but 
    // without it the writes are deleted and nothing gets prefaulted!)
    volatile std::byte* pages = stack;

    for (std::size_t offset = 0; offset < BYTES; offset += STACK_PAGE_SIZE)
    {
      // skip by PAGE_SIZE so we touch each page exactly once (just by access)
      // on a page fault, the ENTIRE page is brought in (the page the memory is at). we are deciding to touch the first one.
        pages[offset] = std::byte{0};
    }
// ============== FUNCTION END ===================
}
} // namespace mm::memory



// why use template for byte size in the prefault_stack function?

// tempaltes are used for ALL compile-time decisions. Because we want to know the stack_size that is being prefaulted at COMPILE time,
// we can force that with a template. we call that "template metaprogramming".

// 