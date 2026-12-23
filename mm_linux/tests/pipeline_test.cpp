/*
 * pipeline_test: the HOT_LOOP_THREAD loop, then the whole path on real threads through
 * pipeline::Pipeline (the same wiring main() runs).
 *
 *   hot_loop alone (packets written into the ring by the test):
 *     add packet .................. reaches the book
 *     bad packet .................. the messages before the bad one stay applied
 *     stop with packets queued .... the loop drains the ring before it returns
 *
 *   Pipeline:
 *     threads ..................... "IO_THREAD" and "HOT_LOOP_THREAD" exist, each pinned to its one core
 *                                   (they pin themselves just after the constructor returns, so the test waits)
 *     end to end .................. test sender --UDP--> IO_THREAD --ring--> HOT_LOOP_THREAD --> Book
 *                                   1000 adds then 500 deletes, 20 messages per packet ->
 *                                   500 orders left, best bid / ask right
 *                                   the sender waits for IO_THREAD to commit each packet before the
 *                                   next, so a late IO_THREAD can't overflow the socket buffer
 *     stop twice .................. the second stop() and the destructor do nothing
 *
 * Test config: the ring holds every packet the end-to-end test sends (static_assert), so
 * the test passes even if the hot thread falls behind (TSan, ctest -j).
 */
#include "hot/hot_loop.hpp"
#include "input/input.hpp"
#include "itch/itch.hpp"
#include "itch_packets.hpp"
#include "memory/memory.hpp"
#include "pipeline/pipeline.hpp"
#include "platform/platform.hpp"
#include "ring/ring.hpp"
#include "test_threads.hpp"

#include <gtest/gtest.h>

#include <array>
#include <cstring>
#include <filesystem>
#include <fstream>
#include <sched.h>
#include <stop_token>
#include <string>
#include <vector>

using namespace mm;
using namespace mm::test;

namespace
{
// ---- test config ----
constexpr std::size_t   SLOT       = 2048;
constexpr std::size_t   SLOTS      = 256;
constexpr std::uint16_t PORT       = 30201;
constexpr unsigned      IO_CORE    = 2;
constexpr unsigned      HOT_CORE   = 1;
constexpr std::uint64_t ORDERS     = 1000;
constexpr std::uint64_t PER_PACKET = 20;
constexpr std::uint64_t PACKETS    = ORDERS / PER_PACKET + ORDERS / 2 / PER_PACKET;
constexpr int           TIMEOUT_S  = 5;
constexpr std::uint16_t LOCATE     = 7;
constexpr std::uint32_t PRICE      = 1'000'000;
static_assert(PACKETS <= SLOTS, "the ring must hold every end-to-end packet, so a slow hot thread can't cause drops");

alignas(kCacheLine) std::byte g_market_memory[1 << 20];
alignas(kCacheLine) std::byte g_ring_memory[SLOTS * SLOT];

constexpr std::array<book::StockConfig, 1> TRADED{
    {{.locate = LOCATE, .close_price = PRICE, .tick = 100, .levels = 1024, .max_orders = 1024}}};

struct TestMarket
{
    memory::HugepageAllocator allocator{g_market_memory};
    book::Market              market{allocator, TRADED};

    book::Book& book() { return *market.book(LOCATE); }
};

// the test plays the IO thread: copy bytes into the next frame and commit.
void push(ring::PacketRing& ring, const Bytes& packet)
{
    std::span<std::byte> frame = ring.spsc_writer_frame();
    ASSERT_FALSE(frame.empty());
    std::memcpy(frame.data(), packet.data(), packet.size());
    ring.spsc_writer_commit(packet.size());
}

bool wait_for_tail(const ring::PacketRing& ring, std::uint64_t count)
{
    return wait_until([&] { return ring.tail().load(std::memory_order_acquire) >= count; }, TIMEOUT_S);
}

bool wait_for_head(const ring::PacketRing& ring, std::uint64_t count)
{
    return wait_until([&] { return ring.head().load(std::memory_order_acquire) >= count; }, TIMEOUT_S);
}

LoopThread hot_thread(ring::PacketRing& ring, book::Market& market)
{
    return LoopThread{[&ring, &market](std::stop_token stop) { hot::hot_loop(ring, market, stop); }};
}

// the core set of this process's thread named `name` (from /proc/self/task/<tid>/comm); empty if none.
cpu_set_t cores_of_thread(const std::string& name)
{
    cpu_set_t cores;
    CPU_ZERO(&cores);
    for (const std::filesystem::directory_entry& task : std::filesystem::directory_iterator{"/proc/self/task"})
    {
        std::ifstream comm{task.path() / "comm"};
        std::string   thread_name;
        std::getline(comm, thread_name);
        if (thread_name == name)
        {
            pid_t tid = std::stoi(task.path().filename().string());
            EXPECT_EQ(::sched_getaffinity(tid, sizeof(cores), &cores), 0);
        }
    }
    return cores;
}
} // namespace

TEST(HotLoop, AddPacketReachesTheBook)
{
    TestMarket       traded;
    ring::PacketRing ring{g_ring_memory, SLOTS, SLOT};
    LoopThread       hot = hot_thread(ring, traded.market);

    push(ring, mold_packet(1, {add_order(1, 'B', 100, PRICE), add_order(2, 'S', 50, PRICE + 100)}));
    ASSERT_TRUE(wait_for_tail(ring, 1));
    hot.stop();

    EXPECT_EQ(traded.book().best_bid().price, PRICE);
    EXPECT_EQ(traded.book().best_bid().qty, 100u);
    EXPECT_EQ(traded.book().best_ask().price, PRICE + 100);
}

TEST(HotLoop, BadPacketKeepsTheMessagesBeforeIt)
{
    TestMarket       traded;
    ring::PacketRing ring{g_ring_memory, SLOTS, SLOT};
    LoopThread       hot = hot_thread(ring, traded.market);

    push(ring, mold_packet(1, {add_order(1, 'B', 100, PRICE), add_order(2, 'Z', 50, PRICE), add_order(3, 'B', 10, PRICE)}));
    ASSERT_TRUE(wait_for_tail(ring, 1));
    hot.stop();

    EXPECT_EQ(traded.book().order_count(), 1u);
    EXPECT_NE(traded.book().order(1), nullptr);
    EXPECT_EQ(traded.book().order(3), nullptr);
}

TEST(HotLoop, StopDrainsTheRingFirst)
{
    TestMarket       traded;
    ring::PacketRing ring{g_ring_memory, SLOTS, SLOT};
    for (std::uint64_t ref = 1; ref <= 10; ++ref)
    {
        push(ring, mold_packet(ref, {add_order(ref, 'B', 10, PRICE)}));
    }

    LoopThread hot = hot_thread(ring, traded.market);
    hot.stop();

    EXPECT_EQ(traded.book().order_count(), 10u);
    EXPECT_EQ(traded.book().best_bid().qty, 100u);
    EXPECT_TRUE(ring.spsc_reader_peek().empty());
}

TEST(Pipeline, ThreadsAreNamedAndPinnedToTheirCores)
{
    TestMarket          traded;
    ring::PacketRing    ring{g_ring_memory, SLOTS, SLOT};
    input::UDP_Receiver receiver{PORT + 1};
    pipeline::Pipeline  pipeline{receiver, ring, traded.market, IO_CORE, HOT_CORE};

    auto pinned_to = [](const std::string& name, unsigned core) {
        cpu_set_t cores = cores_of_thread(name);
        return CPU_COUNT(&cores) == 1 && CPU_ISSET(core, &cores);
    };
    EXPECT_TRUE(wait_until([&] { return pinned_to("IO_THREAD", IO_CORE); }, TIMEOUT_S));
    EXPECT_TRUE(wait_until([&] { return pinned_to("HOT_LOOP_THREAD", HOT_CORE); }, TIMEOUT_S));

    pipeline.stop();
}

TEST(Pipeline, SocketToBookOverTwoThreads)
{
    TestMarket          traded;
    ring::PacketRing    ring{g_ring_memory, SLOTS, SLOT};
    input::UDP_Receiver receiver{PORT};
    Sender              sender;
    pipeline::Pipeline  pipeline{receiver, ring, traded.market, IO_CORE, HOT_CORE};

    // adds: ref r is a buy at PRICE - (r % 10) ticks if r is odd, a sell at PRICE + 1 + (r % 10) ticks if even.
    std::uint64_t seq  = 1;
    std::uint64_t sent = 0;
    for (std::uint64_t first = 1; first <= ORDERS; first += PER_PACKET)
    {
        std::vector<Bytes> messages;
        for (std::uint64_t ref = first; ref < first + PER_PACKET; ++ref)
        {
            if (ref % 2 == 1)
            {
                messages.push_back(add_order(ref, 'B', 10, static_cast<std::uint32_t>(PRICE - (ref % 10) * 100)));
            }
            else
            {
                messages.push_back(add_order(ref, 'S', 10, static_cast<std::uint32_t>(PRICE + 100 + (ref % 10) * 100)));
            }
        }
        sender.send(PORT, mold_packet(seq, messages));
        seq  = seq + messages.size();
        sent = sent + 1;
        ASSERT_TRUE(wait_for_head(ring, sent));
    }
    // deletes: every sell (even ref) -> only the 500 buys are left.
    for (std::uint64_t first = 2; first <= ORDERS; first += 2 * PER_PACKET)
    {
        std::vector<Bytes> messages;
        for (std::uint64_t ref = first; ref < first + 2 * PER_PACKET; ref += 2)
        {
            messages.push_back(order_delete(ref));
        }
        sender.send(PORT, mold_packet(seq, messages));
        seq  = seq + messages.size();
        sent = sent + 1;
        ASSERT_TRUE(wait_for_head(ring, sent));
    }

    ASSERT_TRUE(wait_for_tail(ring, PACKETS));
    pipeline.stop();

    // buys sit at PRICE - 1, 3, 5, 7, 9 ticks, 100 orders each; the best is the 100 refs with r % 10 == 1.
    EXPECT_EQ(traded.book().order_count(), ORDERS / 2);
    EXPECT_EQ(traded.book().best_bid().price, PRICE - 100);
    EXPECT_EQ(traded.book().best_bid().count, 100u);
    EXPECT_EQ(traded.book().best_bid().qty, 1000u);
    EXPECT_EQ(traded.book().best_ask().count, 0u);
}

TEST(Pipeline, StopTwiceIsSafe)
{
    TestMarket          traded;
    ring::PacketRing    ring{g_ring_memory, SLOTS, SLOT};
    input::UDP_Receiver receiver{PORT + 2};
    pipeline::Pipeline  pipeline{receiver, ring, traded.market, IO_CORE, HOT_CORE};

    pipeline.stop();
    EXPECT_NO_THROW(pipeline.stop());
}
