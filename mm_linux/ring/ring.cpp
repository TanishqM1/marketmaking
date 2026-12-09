/*
 * ring: PacketRing layout.
 *
 *   PacketRing(memory, N, slot_size)
 *        |
 *        +-- N == 0 or not a power of two ................ throw invalid_argument
 *        +-- slot_size == 0 or not a kCacheLine multiple . throw invalid_argument
 *        +-- memory not kCacheLine-aligned ............... throw invalid_argument
 *        +-- memory smaller than bytes_required .......... throw invalid_argument
 *        |
 *        +-- slot i starts at memory + i * slot_size; its length header = 0
 */
#include "ring/ring.hpp"

#include <stdexcept>

namespace mm::ring
{
std::size_t PacketRing::bytes_required(std::size_t slot_count, std::size_t slot_size) noexcept
{
    // head, tail, and settings (config values) is in the STACK since it's object-values
    // bytes we need in RAM to create packetring: N slots back to back, each [length | packet].
    return slot_count * slot_size;
}

// constructor. takes in <next free memory, remaining memory, # of slots we want, bytes per slot).
// the ": member{value}" list sets each member BEFORE the body below runs (a member initializer list).
PacketRing::PacketRing(std::span<std::byte> memory, std::size_t slot_count, std::size_t slot_size)
    : m_slot_count{slot_count},   // N, e.g. 4096
      m_mask{slot_count - 1},     // N - 1, e.g. 4095 (slot = index & m_mask)
      m_slot_size{slot_size}      // bytes per slot (8 B length + packet), e.g. 2048
{
    // ensure slot count is NOT 0; it IS a power of 2.
    if (slot_count == 0 || (slot_count & (slot_count - 1)) != 0)
    {
        throw std::invalid_argument("ring slot count must be a non-zero power of two");
    }
    // ensure slot size is not 0; it is a multiple of the CACHE_LINE size.
    if (slot_size == 0 || slot_size % kCacheLine != 0)
    {
        throw std::invalid_argument("ring slot size must be a non-zero multiple of kCacheLine");
    }
    // ensure memory STARTS at a CACHE-ALIGNED byte.
    if (reinterpret_cast<std::uintptr_t>(memory.data()) % kCacheLine != 0)
    {
        throw std::invalid_argument("ring memory must start on a cache line");
    }
    // ensure we HAVE ENOUGH REMAINING SPACE!
    if (memory.size() < bytes_required(slot_count, slot_size))
    {
        throw std::invalid_argument("ring memory is smaller than bytes_required()");
    }

    // memory ptr to the start of the slots.
    m_slots = memory.data();

    // set each slot's length header to 0 (no packet yet). the packet bytes after it aren't touched.
    for (std::size_t i = 0; i < slot_count; ++i)
    {
        std::uint64_t length = 0;
        std::memcpy(m_slots + i * slot_size, &length, sizeof(length));
    }
}
} // namespace mm::ring
