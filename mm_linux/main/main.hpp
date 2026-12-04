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
 *     +-- startup()        mlockall + prefault the stack
 *     +-- HugePageRegion   1 GB hugepage, prefaulted; packet buffer carved from it
 *     +-- UDP_Receiver     socket() + bind()
 *     |
 *     +-- loop forever:    receive(buffer) -> span{ptr, len} -> process_packet()
 */
#pragma once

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

// basic packet buffer (for now). contigous view into the locked hugepage region, no kernel bypass, or anything like that.
using PacketBuffer = std::span<std::byte, PACKET_BUFFER_SIZE>;

// init function
void startup();
} // namespace mm
