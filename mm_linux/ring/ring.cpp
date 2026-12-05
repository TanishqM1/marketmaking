/*
 * ring: PacketRing layout.
 *
 *   PacketRing(memory, N, frame_size)
 *        |
 *        +-- N == 0 or not a power of two ............... throw invalid_argument
 *        +-- frame_size == 0 or not a kCacheLine multiple . throw invalid_argument
 *        +-- memory not kCacheLine-aligned ............... throw invalid_argument
 *        +-- memory smaller than bytes_required .......... throw invalid_argument
 *        |
 *        +-- construct descriptor i = { frames_base + i * frame_size, 0 }
 */
#include "ring/ring.hpp"

#include <memory>
#include <stdexcept>

namespace mm::ring
{
std::size_t PacketRing::bytes_required(std::size_t slot_count, std::size_t frame_size) noexcept
{
    // head, tail, and settings (config values) is in the STACK since it's object-values
    // bytes we need in RAM to create packetring is the descriptor_area + buffer area.
    
    std::size_t descriptor_area = (slot_count * sizeof(Descriptor) + kCacheLine - 1) & ~(kCacheLine - 1);
    std::size_t buffer_area = slot_count * frame_size;
    return descriptor_area + buffer_area;
}

// constructor. takes in <next free memory, remaining memory, # of slots we want, bytes per frame).
// the ": member{value}" list sets each member BEFORE the body below runs (a member initializer list).
PacketRing::PacketRing(std::span<std::byte> memory, std::size_t slot_count, std::size_t frame_size)
    : m_slot_count{slot_count},   // N, e.g. 4096
      m_mask{slot_count - 1},     // N - 1, e.g. 4095 (slot = index & m_mask)
      m_frame_size{frame_size}    // bytes per frame, e.g. 2048
{
    // ensure slot count is NOT 0; it IS a power of 2.
    if (slot_count == 0 || (slot_count & (slot_count - 1)) != 0)
    {
        throw std::invalid_argument("ring slot count must be a non-zero power of two");
    }
    // ensure frame size is not 0; it is a multiple of the CACHE_LINE size.
    if (frame_size == 0 || frame_size % kCacheLine != 0)
    {
        throw std::invalid_argument("ring frame size must be a non-zero multiple of kCacheLine");
    }
    // ensure memory STARTS at a CACHE-ALIGNED byte.
    if (reinterpret_cast<std::uintptr_t>(memory.data()) % kCacheLine != 0)
    {
        throw std::invalid_argument("ring memory must start on a cache line");
    }
    // ensure we HAVE ENOUGH REMAINING SPACE!
    if (memory.size() < bytes_required(slot_count, frame_size))
    {
        throw std::invalid_argument("ring memory is smaller than bytes_required()");
    }

    // same rounding as bytes_required(): frames start on the first cache line after the descriptors.

    // calculate the size of the descriptor area. sizeof(Descriptor) == 16. then, "+ kCacheLine-1" and "& ~(kCacheLine-1)" ensure it is rounded
    // up to a multiple of the cache line size.
    // - "~" is bitwise NOT (flips all bits)
    // - "& ~(kCacheLine-1)" clears the low bits (128-1 = 127 = 0b1111111), rounding DOWN to a multiple of 128.
    //   the "+ kCacheLine-1" before it makes that round UP instead. e.g. 100 -> 227 -> 128.
    std::size_t descriptor_area = (slot_count * sizeof(Descriptor) + kCacheLine - 1) & ~(kCacheLine - 1);
    // memory ptr to the start of the descriptors (stucts)
    m_descriptors               = reinterpret_cast<Descriptor*>(memory.data());
    // memory ptr to the start of the packet buffers.
    std::byte* frames_base      = memory.data() + descriptor_area;

    // 
    for (std::size_t i = 0; i < slot_count; ++i)
    {
        // this is initializing the descriptors, each pointing at its respective FRAME (the frames themselves aren't touched).

        // std::construct_at creates an OBJECT at a given address (without allocating memory).
        // "m_descriptors + i" --> WHERE to create it. It knows the offset is sizeof(Descriptor)!!!!

        Descriptor* descriptor = m_descriptors + i;             // where descriptor i lives (+ i x 16 bytes)
        std::byte*  frame      = frames_base + i * frame_size;  // where frame i starts   (+ i x 2048 bytes)

        // create descriptor i in place, pointing at frame i, with no packet yet.
        std::construct_at(descriptor, Descriptor{.frame = frame, .length = 0});
    }
}
} // namespace mm::ring
