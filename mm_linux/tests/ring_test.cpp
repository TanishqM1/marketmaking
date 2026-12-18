/*
 * ring_test: PacketRing over a plain cache-aligned array (no hugepage).
 *
 *   N = 8, slot 2048    ->  slot i at memory + i * 2048, length header 0, frame right after it
 *   frames              ->  writable end to end, inside their own slot (headers untouched)
 *   slot(index)         ->  index & (N - 1)
 *   head / tail         ->  start at 0, each on its own 128 B-aligned line, at least 128 B apart
 *   bad N / slot size / alignment / size  ->  invalid_argument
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
constexpr std::size_t SLOT  = 2048;
constexpr std::size_t FRAME = SLOT - SLOT_HEADER_SIZE;

alignas(kCacheLine) std::byte g_memory[64 * 1024];

std::uintptr_t address(const void* p)
{
    return reinterpret_cast<std::uintptr_t>(p);
}

// the length header stored at the start of slot i.
std::uint64_t stored_length(std::size_t slot)
{
    std::uint64_t length = 0;
    std::memcpy(&length, g_memory + slot * SLOT, sizeof(length));
    return length;
}
} // namespace

TEST(PacketRing, BytesRequired)
{
    EXPECT_EQ(PacketRing::bytes_required(SLOTS, SLOT), SLOTS * SLOT);
    EXPECT_EQ(PacketRing::bytes_required(4096, 2048), 4096u * 2048u);
}

TEST(PacketRing, ConstructorZeroesLengths)
{
    std::memset(g_memory, 0xFF, sizeof(g_memory));
    PacketRing ring{g_memory, SLOTS, SLOT};

    ASSERT_EQ(ring.slot_count(), SLOTS);
    ASSERT_EQ(ring.slot_size(), SLOT);
    for (std::size_t i = 0; i < SLOTS; ++i)
    {
        EXPECT_EQ(stored_length(i), 0u);
    }
}

TEST(PacketRing, FrameFollowsLengthHeader)
{
    PacketRing           ring{g_memory, SLOTS, SLOT};
    std::span<std::byte> frame = ring.spsc_writer_frame();

    EXPECT_EQ(address(g_memory) % kCacheLine, 0u);
    EXPECT_EQ(frame.data(), g_memory + SLOT_HEADER_SIZE);
    EXPECT_EQ(frame.size(), FRAME);
}

TEST(PacketRing, FramesFillTheirSlotsWithoutOverlap)
{
    PacketRing ring{g_memory, SLOTS, SLOT};
    for (std::size_t i = 0; i < SLOTS; ++i)
    {
        std::span<std::byte> frame = ring.spsc_writer_frame();
        ASSERT_EQ(frame.data(), g_memory + i * SLOT + SLOT_HEADER_SIZE);
        frame.front() = std::byte{0xAB};
        frame.back()  = std::byte{0xCD};
        ring.spsc_writer_commit(FRAME);
    }
    for (std::size_t i = 0; i < SLOTS; ++i)
    {
        EXPECT_EQ(stored_length(i), FRAME);
        EXPECT_EQ(g_memory[i * SLOT + SLOT_HEADER_SIZE], std::byte{0xAB});
        EXPECT_EQ(g_memory[(i + 1) * SLOT - 1], std::byte{0xCD});
    }
}

TEST(PacketRing, SlotMasksIndex)
{
    PacketRing ring{g_memory, SLOTS, SLOT};
    EXPECT_EQ(ring.slot(0), 0u);
    EXPECT_EQ(ring.slot(7), 7u);
    EXPECT_EQ(ring.slot(8), 0u);
    EXPECT_EQ(ring.slot(11), 3u);
}

TEST(PacketRing, IndicesStartAtZeroOnSeparateLines)
{
    PacketRing ring{g_memory, SLOTS, SLOT};
    EXPECT_EQ(ring.head().load(), 0u);
    EXPECT_EQ(ring.tail().load(), 0u);

    std::uintptr_t head = address(&ring.head());
    std::uintptr_t tail = address(&ring.tail());
    EXPECT_EQ(head % kFalseSharingAlign, 0u);
    EXPECT_EQ(tail % kFalseSharingAlign, 0u);
    EXPECT_GE(tail > head ? tail - head : head - tail, kFalseSharingAlign);
    EXPECT_GE(sizeof(PacketRing), 5 * kFalseSharingAlign);
}

TEST(PacketRing, BadSlotCountThrows)
{
    EXPECT_THROW(PacketRing(g_memory, 0, SLOT), std::invalid_argument);
    EXPECT_THROW(PacketRing(g_memory, 6, SLOT), std::invalid_argument);
}

TEST(PacketRing, BadSlotSizeThrows)
{
    EXPECT_THROW(PacketRing(g_memory, SLOTS, 0), std::invalid_argument);
    EXPECT_THROW(PacketRing(g_memory, SLOTS, 100), std::invalid_argument);
}

TEST(PacketRing, MisalignedMemoryThrows)
{
    std::span<std::byte> shifted{g_memory + 8, sizeof(g_memory) - 8};
    EXPECT_THROW(PacketRing(shifted, SLOTS, SLOT), std::invalid_argument);
}

TEST(PacketRing, MemoryTooSmallThrows)
{
    std::span<std::byte> small{g_memory, PacketRing::bytes_required(SLOTS, SLOT) - 1};
    EXPECT_THROW(PacketRing(small, SLOTS, SLOT), std::invalid_argument);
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
    PacketRing ring{g_memory, SLOTS, SLOT};
    EXPECT_TRUE(ring.spsc_reader_peek().empty());
    EXPECT_EQ(ring.spsc_writer_frame().size(), FRAME);
}

TEST(PacketRing, FullAfterNPushes)
{
    PacketRing ring{g_memory, SLOTS, SLOT};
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
    PacketRing           ring{g_memory, SLOTS, SLOT};
    std::span<std::byte> frame = ring.spsc_writer_frame();
    frame[0]                   = std::byte{0x11};
    frame[99]                  = std::byte{0x22};
    ring.spsc_writer_commit(100);

    std::span<const std::byte> packet = ring.spsc_reader_peek();
    ASSERT_EQ(packet.size(), 100u);
    EXPECT_EQ(packet.data(), g_memory + SLOT_HEADER_SIZE);
    EXPECT_EQ(stored_length(0), 100u);
    EXPECT_EQ(packet[0], std::byte{0x11});
    EXPECT_EQ(packet[99], std::byte{0x22});

    EXPECT_EQ(ring.spsc_reader_peek().data(), packet.data());
    ring.spsc_reader_release();
    EXPECT_TRUE(ring.spsc_reader_peek().empty());
}

TEST(PacketRing, WrapsAroundInOrder)
{
    PacketRing    ring{g_memory, SLOTS, SLOT};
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
    PacketRing              ring{g_memory, SLOTS, SLOT};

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
