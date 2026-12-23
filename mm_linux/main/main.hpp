/*
 * main: process startup, the two worker threads, and shutdown.
 *
 * Everything that is slow or can fail happens on the main thread before the workers
 * are let go: allocating and touching memory, opening the socket, pinning and naming
 * threads. Once they run, the hot path only reuses what startup prepared; it never
 * allocates or throws.
 *
 *   main() (core 0)
 *     |
 *     +-- block SIGINT / SIGTERM   every thread created after this inherits the block
 *     +-- startup()                pin to HOT_CORE + mlockall + prefault the stack
 *     +-- HugePageRegion           1 GB hugepage, prefaulted (memory_test proves it: 1 GB pages, all resident)
 *     +-- HugepageAllocator        hands out cache-aligned pieces of it, in order:
 *     |     PacketRing slots, Market
 *     +-- UDP_Receiver             socket() + bind()
 *     +-- re-pin main to MAIN_CORE
 *     +-- Pipeline                 IO_THREAD, HOT_LOOP_THREAD: each pins + names itself, then loops
 *     +-- sigwait                  sleeps (no CPU) until Ctrl-C / kill
 *     +-- stop IO, join; stop hot (drains the ring), join; print alerts
 *
 *   IO_THREAD (IO_CORE)        recvfrom -> ring frame -> commit        input/io_loop
 *   HOT_LOOP_THREAD (HOT_CORE) ring -> process_packet -> books         hot/hot_loop
 */
#pragma once

#include "book/market.hpp"

#include <array>
#include <cstddef>
#include <cstdint>
#include <span>

namespace mm
{
    // constants, scalable per computer architecture
inline constexpr std::uint16_t INPUT_PORT         = 30001;
// size of the hugepage region (1 GB = one 1 GB hugepage). all hot memory (the ring, the books) is carved from it.
// TODO(#44): move to the config file.
inline constexpr std::size_t   HOT_REGION_SIZE     = std::size_t{1} << 30;
// bytes of the main thread's stack prefaulted at startup (4 MB), so the hot loop's calls never page-fault.
// TODO(#44): move to the config file.
inline constexpr std::size_t   STACK_PREFAULT_SIZE = 4 * 1024 * 1024;
// how many packets can wait in the ring at once (power of two). not bytes: bytes = slots x SLOT_SIZE (8 MB).
// TODO(#44): move to the config file.
// TODO(#58): size it for p99 on the PC (a ring that fits in L2 keeps slots in cache).
inline constexpr std::size_t   RING_SLOTS          = 4096;
// bytes per ring slot: 8 B length + up to 2040 B of packet (above a 1472 B UDP payload / ~1518 B Ethernet frame).
// TODO(#44): move to the config file.
inline constexpr std::size_t   SLOT_SIZE           = 2048;
// cores each thread is pinned to: main shares core 0 with the OS (it sleeps in sigwait while the
// loops run); the IO and hot threads each get a core to themselves.
// TODO(#44): move to the config file.
inline constexpr unsigned      MAIN_CORE           = 0;
inline constexpr unsigned      HOT_CORE            = 1;
inline constexpr unsigned      IO_CORE             = 2;
// stocks we trade (placeholder: 2 stocks + 1 ETF): locate, last close, tick, levels (window = close +- levels/2 ticks),
// max live orders.
// TODO(#44): move to the config file.
// TODO(#46): get each locate from the ITCH R (stock directory) messages at startup instead of hardcoding it.
// TODO(#49): size levels and max_orders from a replayed real day.
inline constexpr std::array<book::StockConfig, 3> STOCKS{{
    {.locate = 1, .close_price = 1'500'000, .tick = 100, .levels = 32768, .max_orders = 1u << 20},
    {.locate = 2, .close_price = 4'200'000, .tick = 100, .levels = 131072, .max_orders = 1u << 20},
    {.locate = 3, .close_price = 5'900'000, .tick = 100, .levels = 131072, .max_orders = 1u << 20},
}};

// init function
void startup();
} // namespace mm
