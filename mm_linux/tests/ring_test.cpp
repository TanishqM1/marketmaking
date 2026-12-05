/*
 * ring_test: PacketRing layout over a plain cache-aligned array (no hugepage).
 *
 *   N = 8, frame 2048   ->  descriptor i -> frames_base + i * 2048, length 0
 *                           descriptors + frames aligned, no overlap, fits
 *   N = 4               ->  64 B of descriptors, frames still start on a line
 *   slot(index)         ->  index & (N - 1)
 *   head / tail         ->  start at 0, on different cache lines
 *   bad N / frame size / alignment / size  ->  invalid_argument
 */
#include "ring/ring.hpp"

#include <gtest/gtest.h>

#include <cstdint>
#include <stdexcept>

using namespace mm;
using namespace mm::ring;

namespace
{
constexpr std::size_t SLOTS = 8;
constexpr std::size_t FRAME = 2048;

alignas(kCacheLine) std::byte g_memory[64 * 1024];

std::uintptr_t address(const void* p)
{
    return reinterpret_cast<std::uintptr_t>(p);
}

std::size_t expected_descriptor_area(std::size_t slots)
{
    return (slots * sizeof(Descriptor) + kCacheLine - 1) / kCacheLine * kCacheLine;
}
} // namespace

TEST(PacketRing, BytesRequired)
{
    EXPECT_EQ(PacketRing::bytes_required(SLOTS, FRAME), expected_descriptor_area(SLOTS) + SLOTS * FRAME);
    EXPECT_EQ(PacketRing::bytes_required(4096, 2048), 4096 * 16 + 4096 * 2048);
}

TEST(PacketRing, DescriptorsPointAtTheirFrames)
{
    PacketRing ring{g_memory, SLOTS, FRAME};
    std::byte* frames_base = g_memory + expected_descriptor_area(SLOTS);

    ASSERT_EQ(ring.slot_count(), SLOTS);
    ASSERT_EQ(ring.frame_size(), FRAME);
    for (std::size_t i = 0; i < SLOTS; ++i)
    {
        EXPECT_EQ(ring.descriptor(i).frame, frames_base + i * FRAME);
        EXPECT_EQ(ring.descriptor(i).length, 0u);
    }
}

TEST(PacketRing, AlignedAndInBounds)
{
    PacketRing ring{g_memory, SLOTS, FRAME};
    std::uintptr_t begin = address(g_memory);
    std::uintptr_t end   = begin + PacketRing::bytes_required(SLOTS, FRAME);

    EXPECT_EQ(address(&ring.descriptor(0)) % kCacheLine, 0u);
    EXPECT_EQ(address(&ring.descriptor(0)), begin);
    std::uintptr_t descriptors_end = address(&ring.descriptor(SLOTS - 1)) + sizeof(Descriptor);

    for (std::size_t i = 0; i < SLOTS; ++i)
    {
        std::uintptr_t frame = address(ring.descriptor(i).frame);
        EXPECT_EQ(frame % kCacheLine, 0u);
        EXPECT_GE(frame, descriptors_end);
        EXPECT_LE(frame + FRAME, end);
    }
}

TEST(PacketRing, FramesWritable)
{
    PacketRing ring{g_memory, SLOTS, FRAME};
    for (std::size_t i = 0; i < SLOTS; ++i)
    {
        std::byte* frame     = ring.descriptor(i).frame;
        frame[0]             = std::byte{0xAB};
        frame[FRAME - 1]     = std::byte{0xCD};
        EXPECT_EQ(frame[0], std::byte{0xAB});
        EXPECT_EQ(frame[FRAME - 1], std::byte{0xCD});
    }
}

TEST(PacketRing, SmallRingFramesStillAligned)
{
    PacketRing ring{g_memory, 4, FRAME};
    EXPECT_EQ(address(ring.descriptor(0).frame) % kCacheLine, 0u);
    EXPECT_GE(address(ring.descriptor(0).frame), address(g_memory) + 4 * sizeof(Descriptor));
}

TEST(PacketRing, SlotMasksIndex)
{
    PacketRing ring{g_memory, SLOTS, FRAME};
    EXPECT_EQ(ring.slot(0), 0u);
    EXPECT_EQ(ring.slot(7), 7u);
    EXPECT_EQ(ring.slot(8), 0u);
    EXPECT_EQ(ring.slot(11), 3u);
}

TEST(PacketRing, IndicesStartAtZeroOnSeparateLines)
{
    PacketRing ring{g_memory, SLOTS, FRAME};
    EXPECT_EQ(ring.head().load(), 0u);
    EXPECT_EQ(ring.tail().load(), 0u);

    std::uintptr_t head = address(&ring.head());
    std::uintptr_t tail = address(&ring.tail());
    EXPECT_EQ(head % kCacheLine, 0u);
    EXPECT_EQ(tail % kCacheLine, 0u);
    EXPECT_GE(tail > head ? tail - head : head - tail, kCacheLine);
}

TEST(PacketRing, BadSlotCountThrows)
{
    EXPECT_THROW(PacketRing(g_memory, 0, FRAME), std::invalid_argument);
    EXPECT_THROW(PacketRing(g_memory, 6, FRAME), std::invalid_argument);
}

TEST(PacketRing, BadFrameSizeThrows)
{
    EXPECT_THROW(PacketRing(g_memory, SLOTS, 0), std::invalid_argument);
    EXPECT_THROW(PacketRing(g_memory, SLOTS, 100), std::invalid_argument);
}

TEST(PacketRing, MisalignedMemoryThrows)
{
    std::span<std::byte> shifted{g_memory + 8, sizeof(g_memory) - 8};
    EXPECT_THROW(PacketRing(shifted, SLOTS, FRAME), std::invalid_argument);
}

TEST(PacketRing, MemoryTooSmallThrows)
{
    std::span<std::byte> small{g_memory, PacketRing::bytes_required(SLOTS, FRAME) - 1};
    EXPECT_THROW(PacketRing(small, SLOTS, FRAME), std::invalid_argument);
}
