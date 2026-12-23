/*
 * memory_test: HugePageRegion on 1 GB pages, plus lock_all_memory.
 *
 *   region{1 GB}              ->  size, 1 GB alignment, zeroed, writable
 *   bad sizes                 ->  invalid_argument
 *   more pages than reserved  ->  system_error (the "reserve them" hint)
 *   HugepageAllocator         ->  pieces back to back; not whole cache lines / misaligned region -> invalid_argument;
 *                                out of room -> length_error
 *                                construct<T>: built in place at max(alignof(T), kFalseSharingAlign) (skips
 *                                ahead if needed), takes whole kFalseSharingAlign blocks
 *   region{1 GB} in /proc/self/smaps  ->  one 1 GB mapping, KernelPageSize 1 GB (hugetlb: never swapped),
 *                                        Private_Hugetlb 1 GB (every page resident: MAP_POPULATE prefaulted it).
 *                                        Locked: is always 0 for hugetlb, even under mlockall, so it isn't checked.
 *
 *   lock_all_memory()         ->  VmLck in /proc/self/status goes above 0
 *
 * Needs one free 1 GB page (setup reserves two: one for mm, one for tests).
 * The lock test is skipped under ASan / TSan: their mlockall interceptor returns 0 without
 * locking anything, so the test would prove nothing.
 */
#include "memory/memory.hpp"
#include "platform/platform.hpp"

#include <gtest/gtest.h>

#include <cstdint>
#include <fstream>
#include <span>
#include <stdexcept>
#include <string>
#include <system_error>

using namespace mm::memory;

#if defined(__SANITIZE_ADDRESS__) || defined(__SANITIZE_THREAD__)
#define MM_SANITIZER 1
#elif defined(__has_feature)
#if __has_feature(address_sanitizer) || __has_feature(thread_sanitizer)
#define MM_SANITIZER 1
#endif
#endif

TEST(HugePageRegion, SizeAlignmentAndZeroed)
{
    HugePageRegion region{ONE_GB};
    std::span<std::byte> bytes = region.bytes();

    EXPECT_EQ(bytes.size(), ONE_GB);
    EXPECT_EQ(reinterpret_cast<std::uintptr_t>(bytes.data()) % ONE_GB, 0u);
    EXPECT_EQ(bytes.front(), std::byte{0});
    EXPECT_EQ(bytes.back(), std::byte{0});
}

TEST(HugePageRegion, Writable)
{
    HugePageRegion region{ONE_GB};
    std::span<std::byte> bytes = region.bytes();

    bytes.front() = std::byte{0xAB};
    bytes.back()  = std::byte{0xCD};
    EXPECT_EQ(bytes.front(), std::byte{0xAB});
    EXPECT_EQ(bytes.back(), std::byte{0xCD});
}

TEST(HugePageRegion, SizeNotPageMultipleThrows)
{
    EXPECT_THROW(HugePageRegion(ONE_GB + 1), std::invalid_argument);
    EXPECT_THROW(HugePageRegion(ONE_GB / 2), std::invalid_argument);
    EXPECT_THROW(HugePageRegion(0), std::invalid_argument);
}

TEST(HugePageRegion, MorePagesThanReservedThrows)
{
    EXPECT_THROW(HugePageRegion(64 * ONE_GB), std::system_error);
}

namespace
{
alignas(256) std::byte g_plain[4096];

struct alignas(256) Wide
{
    std::uint64_t value;
};

struct Small
{
    std::uint64_t value;
};
} // namespace

TEST(HugepageAllocator, PiecesAreBackToBack)
{
    HugepageAllocator    allocator{g_plain};
    std::span<std::byte> a = allocator.allocate_memory(mm::kCacheLine);
    std::span<std::byte> b = allocator.allocate_memory(3 * mm::kCacheLine);
    std::span<std::byte> c = allocator.allocate_memory(mm::kCacheLine);

    EXPECT_EQ(a.data(), g_plain);
    EXPECT_EQ(b.data(), a.data() + a.size());
    EXPECT_EQ(c.data(), b.data() + b.size());
    EXPECT_EQ(b.size(), 3 * mm::kCacheLine);
    EXPECT_EQ(allocator.remaining(), sizeof(g_plain) - 5 * mm::kCacheLine);
}

TEST(HugepageAllocator, ConstructSkipsToTheTypesAlignment)
{
    HugepageAllocator allocator{g_plain};
    (void)allocator.allocate_memory(mm::kCacheLine);

    Wide& wide = allocator.construct<Wide>(Wide{.value = 42});
    EXPECT_EQ(reinterpret_cast<std::byte*>(&wide), g_plain + 256);
    EXPECT_EQ(wide.value, 42u);
    EXPECT_EQ(allocator.remaining(), sizeof(g_plain) - 2 * 256);
}

TEST(HugepageAllocator, ConstructTakesWholeFalseSharingBlocks)
{
    HugepageAllocator allocator{g_plain};
    (void)allocator.allocate_memory(mm::kCacheLine);

    Small&     small  = allocator.construct<Small>(Small{.value = 7});
    std::byte* start  = reinterpret_cast<std::byte*>(&small);
    EXPECT_EQ(reinterpret_cast<std::uintptr_t>(start) % mm::kFalseSharingAlign, 0u);
    EXPECT_EQ(small.value, 7u);
    EXPECT_EQ(allocator.remaining(), sizeof(g_plain) - static_cast<std::size_t>(start - g_plain) - mm::kFalseSharingAlign);
}

TEST(HugepageAllocator, NotWholeCacheLinesThrows)
{
    HugepageAllocator allocator{g_plain};
    EXPECT_THROW((void)allocator.allocate_memory(1), std::invalid_argument);
    EXPECT_THROW((void)allocator.allocate_memory(mm::kCacheLine + 8), std::invalid_argument);
    EXPECT_EQ(allocator.remaining(), sizeof(g_plain));
}

TEST(HugepageAllocator, MisalignedRegionThrows)
{
    EXPECT_THROW(HugepageAllocator(std::span<std::byte>{g_plain}.subspan(8)), std::invalid_argument);
    EXPECT_THROW(HugepageAllocator(std::span<std::byte>{g_plain}.first(sizeof(g_plain) - 8)), std::invalid_argument);
}

TEST(HugepageAllocator, OutOfRoomThrows)
{
    HugepageAllocator allocator{g_plain};
    EXPECT_THROW((void)allocator.allocate_memory(sizeof(g_plain) + mm::kCacheLine), std::length_error);
    EXPECT_EQ(allocator.allocate_memory(sizeof(g_plain)).size(), sizeof(g_plain));
    EXPECT_EQ(allocator.remaining(), 0u);
    EXPECT_THROW((void)allocator.allocate_memory(mm::kCacheLine), std::length_error);
}

namespace
{
struct SmapsEntry
{
    std::uint64_t bytes{0};
    std::uint64_t page_kb{0};
    std::uint64_t hugetlb_kb{0};
};

// the /proc/self/smaps block of the mapping that starts at `start`; all zero if there is none.
//   f73e80000000-f73ec0000000 rw-p 00000000 00:11 105257   /anon_hugepage (deleted)
//   KernelPageSize:  1048576 kB
//   Private_Hugetlb: 1048576 kB
SmapsEntry smaps_of(const void* start)
{
    SmapsEntry    entry;
    bool          inside = false;
    std::ifstream smaps{"/proc/self/smaps"};
    std::string   line;
    while (std::getline(smaps, line))
    {
        std::size_t dash  = line.find('-');
        std::size_t space = line.find(' ');
        bool        header = dash != std::string::npos && space != std::string::npos && dash < space &&
                      line.find(':') > space;
        if (header)
        {
            if (inside)
            {
                break;
            }
            std::uint64_t from = std::stoull(line.substr(0, dash), nullptr, 16);
            std::uint64_t to   = std::stoull(line.substr(dash + 1, space - dash - 1), nullptr, 16);
            if (from == reinterpret_cast<std::uintptr_t>(start))
            {
                inside      = true;
                entry.bytes = to - from;
            }
            continue;
        }
        if (inside && line.starts_with("KernelPageSize:"))
        {
            entry.page_kb = std::stoull(line.substr(line.find(':') + 1));
        }
        if (inside && line.starts_with("Private_Hugetlb:"))
        {
            entry.hugetlb_kb = std::stoull(line.substr(line.find(':') + 1));
        }
    }
    return entry;
}
} // namespace

TEST(HugePageRegion, BackedBy1GbPagesAllResident)
{
    HugePageRegion region{ONE_GB};
    SmapsEntry     entry = smaps_of(region.bytes().data());

    EXPECT_EQ(entry.bytes, ONE_GB);
    EXPECT_EQ(entry.page_kb, ONE_GB / 1024);
    EXPECT_EQ(entry.hugetlb_kb, ONE_GB / 1024);
}

TEST(Memory, LockAllMemoryLocksTheProcess)
{
#if defined(MM_SANITIZER)
    GTEST_SKIP() << "sanitizers turn mlockall into a no-op";
#endif
    ASSERT_NO_THROW(lock_all_memory());

    std::ifstream status{"/proc/self/status"};
    std::string   line;
    std::uint64_t locked_kb = 0;
    while (std::getline(status, line))
    {
        if (line.starts_with("VmLck:"))
        {
            locked_kb = std::stoull(line.substr(line.find(':') + 1));
        }
    }
    EXPECT_GT(locked_kb, 0u);
}
