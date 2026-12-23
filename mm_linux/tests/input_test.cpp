/*
 * input_test: UDP_Receiver::receive and the IO_THREAD loop over a real loopback socket.
 *
 *   receive(): 100 B -> span of 100 bytes;  nothing waiting / 0 B / 3000 B (oversized) -> empty span
 *   discard(): a packet waiting -> true and it's gone (the next receive gets the one after);  nothing -> false
 *   io_loop in a jthread, a test sender on 127.0.0.1:
 *     normal packets ......... land in the ring in order, bytes intact
 *     empty / oversized ...... skipped (the next packet takes slot 0), TODO(#43)
 *     request_stop ........... the loop returns
 *   io_loop called directly with stop already requested (it returns once nothing is waiting):
 *     2-slot ring, no reader . 2 committed, the 3rd dropped (read out of the socket)
 *
 * Each test binds its own port so tests never see each other's packets.
 * UDP_Receiver can't be copied (static_assert): a copy would close the same fd twice.
 */
#include "input/input.hpp"
#include "input/io_loop.hpp"
#include "platform/platform.hpp"
#include "ring/ring.hpp"
#include "test_threads.hpp"

#include <gtest/gtest.h>

#include <cstdint>
#include <stop_token>
#include <type_traits>
#include <vector>

using namespace mm;
using namespace mm::input;
using mm::test::LoopThread;
using mm::test::Sender;
using mm::test::wait_until;

namespace
{
constexpr std::size_t SLOT       = 2048;
constexpr std::size_t RING_SLOTS = 8;
constexpr int         TIMEOUT_S  = 1;

static_assert(!std::is_copy_constructible_v<UDP_Receiver> && !std::is_copy_assignable_v<UDP_Receiver>,
              "a copy would close the same socket twice");

alignas(kCacheLine) std::byte g_ring_memory[RING_SLOTS * SLOT];
alignas(kCacheLine) std::byte g_buffer[SLOT];

std::vector<std::byte> packet_of(std::size_t size, std::uint8_t fill)
{
    return std::vector<std::byte>(size, static_cast<std::byte>(fill));
}

// polls until a non-empty packet arrives, or the timeout passes.
std::span<const std::byte> receive_waiting(UDP_Receiver& receiver, std::span<std::byte> buffer)
{
    std::span<const std::byte> packet;
    wait_until(
        [&] {
            packet = receiver.receive(buffer);
            return !packet.empty();
        },
        TIMEOUT_S);
    return packet;
}

bool wait_for_head(const ring::PacketRing& ring, std::uint64_t count)
{
    return wait_until([&] { return ring.head().load(std::memory_order_acquire) >= count; }, TIMEOUT_S);
}

LoopThread io_thread(UDP_Receiver& receiver, ring::PacketRing& ring)
{
    return LoopThread{[&receiver, &ring](std::stop_token stop) { io_loop(receiver, ring, stop); }};
}
} // namespace

TEST(Receive, NothingWaiting)
{
    UDP_Receiver receiver{30101};
    EXPECT_TRUE(receiver.receive(g_buffer).empty());
}

TEST(Receive, PacketThenEmptyAndOversizedComeBackEmpty)
{
    UDP_Receiver receiver{30102};
    Sender       sender;

    sender.send(30102, packet_of(100, 0xAB));
    std::span<const std::byte> packet = receive_waiting(receiver, g_buffer);
    ASSERT_EQ(packet.size(), 100u);
    EXPECT_EQ(packet.data(), g_buffer);
    EXPECT_EQ(packet[99], std::byte{0xAB});

    // 0 B and 3000 B, then a 64 B marker: once the marker arrives, the two before it were read.
    sender.send(30102, {});
    sender.send(30102, packet_of(3000, 0x01));
    sender.send(30102, packet_of(64, 0x02));
    std::span<const std::byte> marker = receive_waiting(receiver, g_buffer);
    ASSERT_EQ(marker.size(), 64u);
    EXPECT_EQ(marker[0], std::byte{0x02});

    EXPECT_TRUE(receiver.receive(g_buffer).empty());
}

TEST(Receive, DiscardDropsOnePacket)
{
    UDP_Receiver receiver{30107};
    Sender       sender;
    EXPECT_FALSE(receiver.discard());

    sender.send(30107, packet_of(100, 1));
    sender.send(30107, packet_of(100, 2));
    ASSERT_TRUE(wait_until([&] { return receiver.discard(); }, TIMEOUT_S));

    std::span<const std::byte> next = receive_waiting(receiver, g_buffer);
    ASSERT_EQ(next.size(), 100u);
    EXPECT_EQ(next[0], std::byte{2});
    EXPECT_FALSE(receiver.discard());
}

TEST(IoLoop, PacketsLandInTheRingInOrder)
{
    UDP_Receiver     receiver{30103};
    ring::PacketRing ring{g_ring_memory, RING_SLOTS, SLOT};
    Sender           sender;
    LoopThread       io = io_thread(receiver, ring);

    sender.send(30103, packet_of(100, 1));
    sender.send(30103, packet_of(1472, 2));
    ASSERT_TRUE(wait_for_head(ring, 2));
    io.stop();

    std::span<const std::byte> first = ring.spsc_reader_peek();
    ASSERT_EQ(first.size(), 100u);
    EXPECT_EQ(first[0], std::byte{1});
    EXPECT_EQ(first[99], std::byte{1});
    ring.spsc_reader_release();

    std::span<const std::byte> second = ring.spsc_reader_peek();
    ASSERT_EQ(second.size(), 1472u);
    EXPECT_EQ(second[1471], std::byte{2});
    ring.spsc_reader_release();

    EXPECT_TRUE(ring.spsc_reader_peek().empty());
}

TEST(IoLoop, EmptyAndOversizedAreSkipped)
{
    UDP_Receiver     receiver{30104};
    ring::PacketRing ring{g_ring_memory, RING_SLOTS, SLOT};
    Sender           sender;
    LoopThread       io = io_thread(receiver, ring);

    sender.send(30104, {});
    sender.send(30104, packet_of(3000, 9));
    sender.send(30104, packet_of(64, 7));
    ASSERT_TRUE(wait_for_head(ring, 1));
    io.stop();

    std::span<const std::byte> only = ring.spsc_reader_peek();
    ASSERT_EQ(only.size(), 64u);
    EXPECT_EQ(only[0], std::byte{7});
    ring.spsc_reader_release();
    EXPECT_TRUE(ring.spsc_reader_peek().empty());
}

TEST(IoLoop, RingFullDropsTheThirdPacket)
{
    UDP_Receiver     receiver{30105};
    ring::PacketRing ring{g_ring_memory, 2, SLOT};
    Sender           sender;
    sender.send(30105, packet_of(64, 1));
    sender.send(30105, packet_of(64, 2));
    sender.send(30105, packet_of(64, 3));

    std::stop_source stopped;
    stopped.request_stop();
    io_loop(receiver, ring, stopped.get_token());

    EXPECT_EQ(ring.head().load(), 2u);
    EXPECT_EQ(ring.spsc_reader_peek()[0], std::byte{1});
    ring.spsc_reader_release();
    EXPECT_EQ(ring.spsc_reader_peek()[0], std::byte{2});
    ring.spsc_reader_release();
    EXPECT_TRUE(ring.spsc_reader_peek().empty());
    EXPECT_TRUE(receiver.receive(g_buffer).empty());
}

TEST(IoLoop, StopWithNoTrafficReturns)
{
    UDP_Receiver     receiver{30106};
    ring::PacketRing ring{g_ring_memory, RING_SLOTS, SLOT};
    LoopThread       io = io_thread(receiver, ring);
    io.stop();
    EXPECT_EQ(ring.head().load(), 0u);
}
