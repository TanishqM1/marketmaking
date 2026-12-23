/*
 * input_test: UDP_Receiver::receive and the IO_THREAD loop over a real loopback socket.
 *
 *   receive(): nothing waiting -> Nothing;  100 B -> Packet, 100;  0 B -> Empty;  3000 B -> Oversized
 *   io_loop in a jthread, a test sender on 127.0.0.1:
 *     normal packets ......... land in the ring in order, bytes intact, no alert
 *     empty / oversized ...... skipped (the next packet takes slot 0), alert
 *     request_stop ........... the loop returns
 *   io_loop called directly with stop already requested (it returns once nothing is waiting):
 *     2-slot ring, no reader . 2 committed, the 3rd dropped, alert
 *
 * Each test binds its own port so tests never see each other's packets.
 */
#include "input/input.hpp"
#include "input/io_loop.hpp"
#include "platform/platform.hpp"
#include "ring/ring.hpp"
#include "test_threads.hpp"

#include <gtest/gtest.h>

#include <cstdint>
#include <stop_token>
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

alignas(kCacheLine) std::byte g_ring_memory[RING_SLOTS * SLOT];
alignas(kCacheLine) std::byte g_drop_buffer[SLOT];

std::vector<std::byte> packet_of(std::size_t size, std::uint8_t fill)
{
    return std::vector<std::byte>(size, static_cast<std::byte>(fill));
}

// polls until a packet (or anything but Nothing) arrives, or the timeout passes.
ReceiveResult receive_waiting(UDP_Receiver& receiver, std::span<std::byte> buffer)
{
    ReceiveResult result{.status = ReceiveStatus::Nothing, .length = 0};
    wait_until(
        [&] {
            result = receiver.receive(buffer);
            return result.status != ReceiveStatus::Nothing;
        },
        TIMEOUT_S);
    return result;
}

bool wait_for_head(const ring::PacketRing& ring, std::uint64_t count)
{
    return wait_until([&] { return ring.head().load(std::memory_order_acquire) >= count; }, TIMEOUT_S);
}

LoopThread io_thread(UDP_Receiver& receiver, ring::PacketRing& ring)
{
    return LoopThread{[&receiver, &ring](std::stop_token stop) { return io_loop(receiver, ring, g_drop_buffer, stop); }};
}
} // namespace

TEST(Receive, NothingWaiting)
{
    UDP_Receiver receiver{30101};
    EXPECT_EQ(receiver.receive(g_drop_buffer).status, ReceiveStatus::Nothing);
}

TEST(Receive, PacketEmptyAndOversized)
{
    UDP_Receiver receiver{30102};
    Sender       sender;

    sender.send(30102, packet_of(100, 0xAB));
    ReceiveResult packet = receive_waiting(receiver, g_drop_buffer);
    EXPECT_EQ(packet.status, ReceiveStatus::Packet);
    EXPECT_EQ(packet.length, 100u);
    EXPECT_EQ(g_drop_buffer[99], std::byte{0xAB});

    sender.send(30102, {});
    EXPECT_EQ(receive_waiting(receiver, g_drop_buffer).status, ReceiveStatus::Empty);

    sender.send(30102, packet_of(3000, 0x01));
    EXPECT_EQ(receive_waiting(receiver, g_drop_buffer).status, ReceiveStatus::Oversized);

    EXPECT_EQ(receiver.receive(g_drop_buffer).status, ReceiveStatus::Nothing);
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
    EXPECT_FALSE(io.stop());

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

TEST(IoLoop, EmptyAndOversizedAreSkippedWithAnAlert)
{
    UDP_Receiver     receiver{30104};
    ring::PacketRing ring{g_ring_memory, RING_SLOTS, SLOT};
    Sender           sender;
    LoopThread       io = io_thread(receiver, ring);

    sender.send(30104, {});
    sender.send(30104, packet_of(3000, 9));
    sender.send(30104, packet_of(64, 7));
    ASSERT_TRUE(wait_for_head(ring, 1));
    EXPECT_TRUE(io.stop());

    std::span<const std::byte> only = ring.spsc_reader_peek();
    ASSERT_EQ(only.size(), 64u);
    EXPECT_EQ(only[0], std::byte{7});
    ring.spsc_reader_release();
    EXPECT_TRUE(ring.spsc_reader_peek().empty());
}

TEST(IoLoop, RingFullDropsWithAnAlert)
{
    UDP_Receiver     receiver{30105};
    ring::PacketRing ring{g_ring_memory, 2, SLOT};
    Sender           sender;
    sender.send(30105, packet_of(64, 1));
    sender.send(30105, packet_of(64, 2));
    sender.send(30105, packet_of(64, 3));

    std::stop_source stopped;
    stopped.request_stop();
    EXPECT_TRUE(io_loop(receiver, ring, g_drop_buffer, stopped.get_token()));

    EXPECT_EQ(ring.head().load(), 2u);
    EXPECT_EQ(ring.spsc_reader_peek()[0], std::byte{1});
    ring.spsc_reader_release();
    EXPECT_EQ(ring.spsc_reader_peek()[0], std::byte{2});
    ring.spsc_reader_release();
    EXPECT_TRUE(ring.spsc_reader_peek().empty());
    EXPECT_EQ(receiver.receive(g_drop_buffer).status, ReceiveStatus::Nothing);
}

TEST(IoLoop, StopWithNoTrafficReturnsNoAlert)
{
    UDP_Receiver     receiver{30106};
    ring::PacketRing ring{g_ring_memory, RING_SLOTS, SLOT};
    LoopThread       io = io_thread(receiver, ring);
    EXPECT_FALSE(io.stop());
    EXPECT_EQ(ring.head().load(), 0u);
}
