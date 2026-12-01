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
 *     +-- startup()        prepare memory (zero the packet buffer)
 *     +-- UDP_Receiver     socket() + bind()
 *     |
 *     +-- loop forever:    receive(buffer) -> span{ptr, len} -> process_packet()
 */
#pragma once

#include <array>
#include <cstddef>
#include <cstdint>

namespace mm
{
    // constants, scalable per computer architecture
inline constexpr std::uint16_t INPUT_PORT         = 30001;
inline constexpr std::size_t   PACKET_BUFFER_SIZE = 2048;

// basic packet buffer (for now). contigous array, no memory pinning, kernel bypass, or anything like that.
using PacketBuffer = std::array<std::byte, PACKET_BUFFER_SIZE>;

// init function
void startup(PacketBuffer& buffer);
} // namespace mm
