/*
 * memory_test: HugePageRegion on 1 GB pages, plus lock_all_memory.
 *
 *   region{1 GB}              ->  size, 1 GB alignment, zeroed, writable
 *   bad sizes                 ->  invalid_argument
 *   more pages than reserved  ->  system_error (the "reserve them" hint)
 *   HugepageAllocator         ->  pieces back to back; not whole cache lines / misaligned region -> invalid_argument;
 *                                out of room -> length_error
 *   check_hugepage_region     ->  passes on a HugePageRegion; throws on a plain array, or on part of the region
 *
 * Needs one free 1 GB page (setup reserves two: one for mm, one for tests).
 * The lock test is skipped under AddressSanitizer: ASan reserves terabytes of
 * shadow memory that mlockall would try to lock.
 */
#include "memory/memory.hpp"
#include "platform/platform.hpp"

#include <gtest/gtest.h>

#include <cstdint>
#include <span>
#include <stdexcept>
#include <system_error>

using namespace mm::memory;

#if defined(__SANITIZE_ADDRESS__)
#define MM_ASAN 1
#elif defined(__has_feature)
#if __has_feature(address_sanitizer)
#define MM_ASAN 1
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
alignas(mm::kCacheLine) std::byte g_plain[4096];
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

TEST(CheckHugepageRegion, PassesOnAHugePageRegion)
{
    HugePageRegion region{ONE_GB};
    EXPECT_NO_THROW(check_hugepage_region(region.bytes()));
}

TEST(CheckHugepageRegion, PlainMemoryThrows)
{
    EXPECT_THROW(check_hugepage_region(g_plain), std::runtime_error);
}

TEST(CheckHugepageRegion, PartOfTheRegionThrows)
{
    HugePageRegion region{ONE_GB};
    EXPECT_THROW(check_hugepage_region(region.bytes().first(ONE_GB / 2)), std::runtime_error);
    EXPECT_THROW(check_hugepage_region(region.bytes().subspan(mm::kCacheLine)), std::runtime_error);
}

#if !defined(MM_ASAN)
TEST(Memory, LockAllMemory)
{
    EXPECT_NO_THROW(lock_all_memory());
}
#endif
