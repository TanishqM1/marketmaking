/*
 * memory_test: HugePageRegion on 1 GB pages, plus lock_all_memory.
 *
 *   region{1 GB}              ->  size, 1 GB alignment, zeroed, writable
 *   bad sizes                 ->  invalid_argument
 *   more pages than reserved  ->  system_error (the "reserve them" hint)
 *
 * Needs one free 1 GB page (setup reserves two: one for mm, one for tests).
 * The lock test is skipped under AddressSanitizer: ASan reserves terabytes of
 * shadow memory that mlockall would try to lock.
 */
#include "memory/memory.hpp"

#include <gtest/gtest.h>

#include <cstdint>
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

#if !defined(MM_ASAN)
TEST(Memory, LockAllMemory)
{
    EXPECT_NO_THROW(lock_all_memory());
}
#endif
