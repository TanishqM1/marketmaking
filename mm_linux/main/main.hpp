/*
 * main: process startup and the receive loop.
 *
 * Everything that is slow or can fail happens in startup(), before the first
 * packet: allocating and touching memory, opening sockets, and later pinning
 * threads, mlockall, hugepages, warming caches. Once the loop starts, the hot
 * path only reuses what startup prepared; it never allocates or throws.
 *
 *   main()
 *     |
 *     +-- startup()          pin to HOT_CORE + mlockall + prefault the stack
 *     +-- HugePageRegion     1 GB hugepage, prefaulted
 *     +-- HugepageAllocator  hands out cache-aligned pieces of it, in order:
 *     |     packet buffer, PacketRing, Market
 *     +-- PacketRing         N slots [length | packet] laid out in the hugepage (not used yet)
 *     +-- Market             locate -> per-stock Book (own order index + pool), from STOCKS (not used yet)
 *     +-- UDP_Receiver       socket() + bind()
 *     |
 *     +-- loop forever:      receive(buffer) -> span{ptr, len} -> process_packet()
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
inline constexpr std::size_t   PACKET_BUFFER_SIZE = 2048;
// size of the hugepage region (1 GB = one 1 GB hugepage). all hot memory (packet buffer, later the ring) is carved from it.
// TODO(#44): move to the config file.
inline constexpr std::size_t   HOT_REGION_SIZE     = std::size_t{1} << 30;
// bytes of the main thread's stack prefaulted at startup (4 MB), so the hot loop's calls never page-fault.
// TODO(#44): move to the config file.
inline constexpr std::size_t   STACK_PREFAULT_SIZE = 4 * 1024 * 1024;
// how many packets can wait in the ring at once (power of two). not bytes: bytes = slots x SLOT_SIZE (8 MB).
// TODO(#44): move to the config file.
inline constexpr std::size_t   RING_SLOTS          = 4096;
// bytes per ring slot: 8 B length + up to 2040 B of packet (above a 1472 B UDP payload / ~1518 B Ethernet frame).
// TODO(#44): move to the config file.
inline constexpr std::size_t   SLOT_SIZE           = 2048;
// core the main thread (the hot path: receive -> parse -> ...) is pinned to. core 0 is left to the OS.
// TODO(#44): move to the config file.
inline constexpr unsigned      HOT_CORE            = 1;
// stocks we trade (placeholder: 2 stocks + 1 ETF): locate, last close, tick, levels (window = close +- levels/2 ticks),
// max live orders, overflow price levels per side.
// TODO(#44): move to the config file.
// TODO(#46): get each locate from the ITCH R (stock directory) messages at startup instead of hardcoding it.
// TODO(#49): size levels, max_orders and overflow_levels from a replayed real day.
inline constexpr std::array<book::StockConfig, 3> STOCKS{{
    {.locate = 1, .close_price = 1'500'000, .tick = 100, .levels = 32768, .max_orders = 1u << 18, .overflow_levels = 4096},
    {.locate = 2, .close_price = 4'200'000, .tick = 100, .levels = 131072, .max_orders = 1u << 18, .overflow_levels = 4096},
    {.locate = 3, .close_price = 5'900'000, .tick = 100, .levels = 131072, .max_orders = 1u << 18, .overflow_levels = 4096},
}};

// basic packet buffer (for now). contigous view into the locked hugepage region, no kernel bypass, or anything like that.
using PacketBuffer = std::span<std::byte, PACKET_BUFFER_SIZE>;

// init function
void startup();
} // namespace mm
