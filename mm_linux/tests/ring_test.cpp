/*
 * ring_test: PacketRing layout over a plain cache-aligned array (no hugepage).
 *
 *   N = 8, frame 2048   ->  descriptor i -> frames_base + i * 2048, length 0
 *                           descriptors + frames aligned, no overlap, fits
 *   N = 4               ->  64 B of descriptors, frames still start on a line
 *   slot(index)         ->  index & (N - 1)
 *   head / tail         ->  start at 0, on different cache lines
 *   bad N / frame size / alignment / size  ->  invalid_argument
 *   write / peek / release  ->  empty, full, bytes + length round-trip, wraparound
 *   two threads, 1M packets ->  every sequence number arrives once, in order (run under TSan too)
 */
#include "ring/ring.hpp"

#include <gtest/gtest.h>

#include <cstdint>
#include <cstring>
#include <stdexcept>
#include <thread>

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

namespace
{
// writes `value` into the next free frame and publishes it. false if the ring is full.
bool push(PacketRing& ring, std::uint64_t value)
{
    std::span<std::byte> frame = ring.spsc_writer_frame();
    if (frame.empty())
    {
        return false;
    }
    std::memcpy(frame.data(), &value, sizeof(value));
    ring.spsc_writer_commit(sizeof(value));
    return true;
}

// reads the oldest packet as a uint64_t and releases it. false if the ring is empty.
bool pop(PacketRing& ring, std::uint64_t& value)
{
    std::span<const std::byte> packet = ring.spsc_reader_peek();
    if (packet.empty())
    {
        return false;
    }
    EXPECT_EQ(packet.size(), sizeof(value));
    std::memcpy(&value, packet.data(), sizeof(value));
    ring.spsc_reader_release();
    return true;
}
} // namespace

TEST(PacketRing, StartsEmpty)
{
    PacketRing ring{g_memory, SLOTS, FRAME};
    EXPECT_TRUE(ring.spsc_reader_peek().empty());
    EXPECT_EQ(ring.spsc_writer_frame().size(), FRAME);
}

TEST(PacketRing, FullAfterNPushes)
{
    PacketRing ring{g_memory, SLOTS, FRAME};
    for (std::uint64_t i = 0; i < SLOTS; ++i)
    {
        EXPECT_TRUE(push(ring, i));
    }
    EXPECT_TRUE(ring.spsc_writer_frame().empty());
    EXPECT_EQ(ring.head().load() - ring.tail().load(), SLOTS);

    std::uint64_t value = 0;
    ASSERT_TRUE(pop(ring, value));
    EXPECT_EQ(value, 0u);
    EXPECT_FALSE(ring.spsc_writer_frame().empty());
}

TEST(PacketRing, PeekSeesFrameAndLength)
{
    PacketRing           ring{g_memory, SLOTS, FRAME};
    std::span<std::byte> frame = ring.spsc_writer_frame();
    frame[0]                   = std::byte{0x11};
    frame[99]                  = std::byte{0x22};
    ring.spsc_writer_commit(100);

    std::span<const std::byte> packet = ring.spsc_reader_peek();
    ASSERT_EQ(packet.size(), 100u);
    EXPECT_EQ(packet.data(), ring.descriptor(0).frame);
    EXPECT_EQ(packet[0], std::byte{0x11});
    EXPECT_EQ(packet[99], std::byte{0x22});

    EXPECT_EQ(ring.spsc_reader_peek().data(), packet.data());
    ring.spsc_reader_release();
    EXPECT_TRUE(ring.spsc_reader_peek().empty());
}

TEST(PacketRing, WrapsAroundInOrder)
{
    PacketRing    ring{g_memory, SLOTS, FRAME};
    std::uint64_t next_push = 0;
    std::uint64_t next_pop  = 0;
    while (next_pop < 3 * SLOTS)
    {
        while (next_push < 3 * SLOTS && push(ring, next_push))
        {
            ++next_push;
        }
        std::uint64_t value = 0;
        for (int i = 0; i < 3 && pop(ring, value); ++i)
        {
            EXPECT_EQ(value, next_pop);
            ++next_pop;
        }
    }
    EXPECT_TRUE(ring.spsc_reader_peek().empty());
    EXPECT_EQ(ring.head().load(), 3 * SLOTS);
}

TEST(PacketRing, TwoThreadsInOrderNoGaps)
{
    constexpr std::uint64_t PACKETS = 1'000'000;
    PacketRing              ring{g_memory, SLOTS, FRAME};

    std::thread writer{[&ring] {
        for (std::uint64_t i = 0; i < PACKETS; ++i)
        {
            while (!push(ring, i))
            {
            }
        }
    }};

    std::uint64_t expected = 0;
    std::uint64_t value    = 0;
    while (expected < PACKETS)
    {
        if (pop(ring, value))
        {
            EXPECT_EQ(value, expected);
            expected = value + 1;
        }
    }
    writer.join();
    EXPECT_TRUE(ring.spsc_reader_peek().empty());
}
