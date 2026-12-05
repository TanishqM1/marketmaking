/*
 * ring: the packet ring's memory layout, built once at startup (AF_XDP-shaped).
 *
 * N slots. Each slot is a 16-byte descriptor that points at its own fixed-size
 * frame (one packet per frame). Descriptors and frames are carved, contiguous,
 * out of the locked + prefaulted hugepage region; nothing is allocated here.
 *
 *   memory (a span from the hugepage, kCacheLine-aligned)
 *   [ descriptors: N x 16 B, packed | pad to kCacheLine | frames: N x frame_size ]
 *
 *   descriptor i { frame, length } --frame--> frames_base + i * frame_size
 *
 *   one 128 B cache line holds 8 descriptors:  [ d0 d1 d2 d3 d4 d5 d6 d7 ]
 *
 * Ownership is tracked by two indices, not a per-slot status. Each lives on its
 * own cache line and has exactly one writer:
 *
 *   m_head  written by the producer (the NIC / fake NIC), read by the consumer
 *   m_tail  written by the consumer (the hot loop),       read by the producer
 *
 * The indices count up forever; slot = index & (N - 1), so N is a power of two.
 *
 *   ready (consumer may read)   tail <= i < head      readable:  tail < head
 *   free  (producer may write)  everything else       writable:  head - tail < N
 *   empty: head == tail         full: head - tail == N
 *
 *   N = 8, tail = 4, head = 7:   [ 0 | 1 | 2 | 3 | 4 | 5 | 6 | 7 ]
 *                                                  ^tail       ^head (next write)
 *                                3 ready (4,5,6), 5 free
 *
 * This step only lays the ring out. Advancing head/tail (with release/acquire)
 * and the producer thread come next: TODO(#40).
 */
#pragma once

#include "platform/platform.hpp"

#include <atomic>
#include <cstddef>
#include <cstdint>
#include <span>

namespace mm::ring
{
struct Descriptor
{
    std::byte*    frame;
    std::uint64_t length;
};

static_assert(sizeof(Descriptor) == 16, "8 descriptors per 128 B cache line");
static_assert(std::atomic<std::uint64_t>::is_always_lock_free, "head/tail must not hide a lock");

class PacketRing
{
  public:
    // how many total bytes do we need? (slot_count * frame_size). cannot discard, return total byte amount (size_t).
    [[nodiscard]] static std::size_t bytes_required(std::size_t slot_count, std::size_t frame_size) noexcept;

    // constructor. params are: <ptr to start of next free memory, total remaining memory, # of slots we want, size of each frame>.
    PacketRing(std::span<std::byte> memory, std::size_t slot_count, std::size_t frame_size);

    // safeguard to ensure object CANNOT be copied. (a copy would mean TWO sets of head/tail over the SAME descriptors,
    // each copy thinking it owns slots the other is using. the memory itself is owned by HugePageRegion, not the ring).
    PacketRing(const PacketRing&)            = delete;
    PacketRing& operator=(const PacketRing&) = delete;

    // normal getters, slot_count, frame_size and the current slot (given a specific index). cannot be discarded! (compile-time semantics).
    [[nodiscard]] std::size_t slot_count() const noexcept { return m_slot_count; }
    [[nodiscard]] std::size_t frame_size() const noexcept { return m_frame_size; }
    [[nodiscard]] std::size_t slot(std::uint64_t index) const noexcept { return index & m_mask; }

    // return a reference to the descriptor struct (where it lives in the hugepage) at a slot, which contains ptr to START of frame, and an 8-byte "length" integer.
    [[nodiscard]] const Descriptor& descriptor(std::size_t slot) const noexcept { return m_descriptors[slot]; }

    // getters for head and tail.
    // TODO(#40): add the functions that interact with the ring and update head/tail: the producer's
    // try_push (fill frame + descriptor, then head.store(release)) and the consumer's peek/release
    // (head.load(acquire), read, then tail.store(release)). nothing advances head/tail until then.
    [[nodiscard]] const std::atomic<std::uint64_t>& head() const noexcept { return m_head; }
    [[nodiscard]] const std::atomic<std::uint64_t>& tail() const noexcept { return m_tail; }

  private:
  // creating the head and tail pointers, on their OWN cache line.

  // even though we don't need locks on these two variables (because we only have ONE write thread, the other one is JUST reeading)
  // we want to use std::atomic because we want to make sure that reads are CLEAN. Because they are multi-level reads on the hardware level,
  // we want to avoid partial reads or any undefined behaviour.

  // So we are avoiding DATA RACES.
  // This ensures 1. no torn reads (partial reads), 2. no compiler caching (must re-read), 3. uses release/acquire.

  // because we are going to compare (tail == head) to check if there are packets or not to read, so we MUST make FRESH reads each time!
  // if also ensures we don't read OLD data in the packet buffer ever.
    alignas(kCacheLine) std::atomic<std::uint64_t> m_head{0};
    alignas(kCacheLine) std::atomic<std::uint64_t> m_tail{0};

    // ptr to the START of the descriptors
    alignas(kCacheLine) Descriptor* m_descriptors{nullptr};

    // only variable INITIALIZATION for the # of slots, mask value (N-1, to get slots), and frame size
    // these are UPDATED/SET when the constructor is called!
    std::size_t m_slot_count{0}; 
    std::size_t m_mask{0};
    std::size_t m_frame_size{0};
};

// once I run this on my main PC (windows) with a linux VM, 
// or just normal kernel bypass, I will implement the template metagrogamming version of it, just for clarity, real-word use.

// TEMPLATE VERSION: N (= the slot count, how many packets the ring holds, e.g. RING_SLOTS = 4096)
// fixed at compile time instead of passed in at startup.
//   + the mask is a literal in the machine code (i & 4095), and a bad N fails to compile.
//   - N can't come from the config file (#44) without a rebuild; the speed gain over
//     `index & m_mask` is likely unmeasurable (both are one AND instruction).
//
// template <std::size_t N>
// class PacketRing
// {
//     static_assert(N > 0 && (N & (N - 1)) == 0, "N must be a power of two");
//
//   public:
//     [[nodiscard]] static constexpr std::size_t bytes_required(std::size_t frame_size) noexcept;
//     PacketRing(std::span<std::byte> memory, std::size_t frame_size);
//
//     [[nodiscard]] static constexpr std::size_t slot_count() noexcept { return N; }
//     [[nodiscard]] static constexpr std::size_t slot(std::uint64_t index) noexcept { return index & (N - 1); }
//     ...
//     // the whole body moves into this header: templates must be visible where they're used.
// };
//
// usage:  mm::ring::PacketRing<mm::RING_SLOTS> ring{memory, mm::FRAME_SIZE};
} // namespace mm::ring
