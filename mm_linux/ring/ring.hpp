/*
 * ring: an SPSC (single-producer, single-consumer) packet ring, built once at startup.
 *
 * N fixed-size slots, back to back, carved out of the locked + prefaulted hugepage
 * region; nothing is allocated here. Each slot holds its packet inline: an 8-byte
 * length header, then the packet bytes (the "frame").
 *
 *   memory (a span from the hugepage, kCacheLine-aligned), N x slot_size bytes
 *   [ slot 0 | slot 1 | slot 2 | ... | slot N-1 ]
 *
 *   slot i, at memory + i * slot_size (always on a cache line boundary)
 *   [ length 8 B | frame: up to slot_size - 8 B of packet ..................... ]
 *   |<--------------- first cache line --------------->|
 *
 * The length rides on the packet's first cache line: no separate descriptor line to
 * fetch, and no pointer to follow before the packet bytes.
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
 * Moving packets through it:
 *
 *   writer (IO_THREAD, core 2)                      reader (HOT_LOOP_THREAD, core 1)
 *     f = spsc_writer_frame()   {} if full            p = spsc_reader_peek()    {} if empty
 *     write packet into f                             process_packet(p)         (in place)
 *     spsc_writer_commit(len)   length -> header,     spsc_reader_release()     tail++ (release)
 *                               head++ (release)
 *
 * The release store on head makes the frame bytes + length visible to the reader
 * before it sees the new head (it loads head with acquire). The release store on
 * tail tells the writer the reader is done with that slot. No locks.
 *
 * Each side keeps a private copy of the OTHER side's index (m_cached_tail,
 * m_cached_head) and only re-reads the shared one when the ring looks full / empty,
 * so it doesn't pull the other core's cache line on every packet. Each side also keeps
 * its OWN index in a plain private variable (m_writer_head, m_reader_tail) and only
 * stores it to the shared atomic to publish.
 *
 * Object layout: one writer per line, lines kFalseSharingAlign (128 B) apart even on x86,
 * where the adjacent-line prefetcher pulls 64 B lines in pairs:
 *
 *   line 0  m_head                                  written by writer, read by reader
 *   line 1  m_tail                                  written by reader, read by writer
 *   line 2  m_writer_head, m_cached_tail            writer only
 *   line 3  m_reader_tail, m_cached_head            reader only
 *   line 4  m_slots, m_slot_count, m_mask, m_slot_size   read-only after construction
 *
 * At runtime input/io_loop is the writer (recvfrom straight into the frame) and
 * hot/hot_loop is the reader. With AF_XDP the kernel's RX ring (descriptors into UMEM)
 * replaces this ring on the input path, TODO(#40).
 */
#pragma once

#include "platform/platform.hpp"

#include <atomic>
#include <cstddef>
#include <cstdint>
#include <cstring>
#include <span>

namespace mm::ring
{
inline constexpr std::size_t SLOT_HEADER_SIZE = sizeof(std::uint64_t);

static_assert(std::atomic<std::uint64_t>::is_always_lock_free, "head/tail must not hide a lock");

// some info on how std::atomic is working here. because we rely on two variables (head and tail) to make decisions on how we
// are going to process things, and use memory, it needs to be atomic.

// naturally, the compiler may keep old versions of variables in memory, reorder reads/writes as it sees fit, and delete writes that it deems unnessecary.
// alongside this, a cpu core has a small 'store buffer'
// (writes waiting to reach the cache). on ARM it can drain out of order: another core may see head move before the packet bytes land.

// std::atomic: each access is one indivisible instruction, never cached in a register or deleted, and follows the order given.
//   .load(order) = atomic read, .store(value, order) = atomic write.
//   relaxed  only this access is atomic, nothing around it is ordered       ARM: ldr / str
//   release  (store) nothing before it can move after it                    ARM: stlr
//   acquire  (load)  nothing after it can move before it                    ARM: ldar
//   x86: all three are a plain mov (the hardware already orders them), so they only stop the compiler.

// pairing: writer head.store(release) -> reader head.load(acquire). if the reader sees the new head, it sees the bytes + length too.
// tail is the same in reverse: reader's release = "done with the frame", writer's acquire sees that before reusing it.
// each side loads its OWN index relaxed: it's the only writer, so it always sees its latest value.

class PacketRing
{
  public:
    // how many total bytes do we need? (slot_count * slot_size). cannot discard, return total byte amount (size_t).
    [[nodiscard]] static std::size_t bytes_required(std::size_t slot_count, std::size_t slot_size) noexcept;

    // constructor. params are: <ptr to start of next free memory, total remaining memory, # of slots we want, size of each slot>.
    PacketRing(std::span<std::byte> memory, std::size_t slot_count, std::size_t slot_size);

    // safeguard to ensure object CANNOT be copied. (a copy would mean TWO sets of head/tail over the SAME slots,
    // each copy thinking it owns slots the other is using. the memory itself is owned by HugePageRegion, not the ring).
    PacketRing(const PacketRing&)            = delete;
    PacketRing& operator=(const PacketRing&) = delete;

    // normal getters, slot_count, slot_size and the current slot (given a specific index). cannot be discarded! (compile-time semantics).
    [[nodiscard]] std::size_t slot_count() const noexcept { return m_slot_count; }
    [[nodiscard]] std::size_t slot_size() const noexcept { return m_slot_size; }
    [[nodiscard]] std::size_t slot(std::uint64_t index) const noexcept { return index & m_mask; }

    // getters for head and tail.
    [[nodiscard]] const std::atomic<std::uint64_t>& head() const noexcept { return m_head; }
    [[nodiscard]] const std::atomic<std::uint64_t>& tail() const noexcept { return m_tail; }


    // WRITER CODE

    // returning the <ptr, length> of the available frame.
    [[nodiscard]] std::span<std::byte> spsc_writer_frame() noexcept
    {

        // get the current head index
        std::uint64_t head = m_writer_head;
        // if it's full, then load the most updated tail and check again
        // if it's STILL fill, then return, we cannot write so we drop packets!
        if (head - m_cached_tail == m_slot_count)
        {
            m_cached_tail = m_tail.load(std::memory_order_acquire);
            if (head - m_cached_tail == m_slot_count)
            {
                return {};
            }
        }
        // otherwise return the frame ptr (right after the slot's length header) and its size.
        return {slot_start(head) + SLOT_HEADER_SIZE, m_slot_size - SLOT_HEADER_SIZE};
    }

    void spsc_writer_commit(std::size_t length) noexcept
    {
        std::uint64_t head          = m_writer_head;
        std::uint64_t packet_length = length;
        std::memcpy(slot_start(head), &packet_length, sizeof(packet_length));
        m_writer_head = head + 1;
        m_head.store(m_writer_head, std::memory_order_release);
    }

    // READER code

    // std::span return type is <ptr, byte> accessed by .data() and .size(). (std::byte is JUST the type).

    // [[nodiscard]] -> value must be used. "noexcept" -> function WONT throw exception.
    // this is mostly for clean code & documentation
    [[nodiscard]] std::span<const std::byte> spsc_reader_peek() noexcept
    {
        // retrieve the index that the tail is at. (not slot #!)
        // std::memory_order_relaxed provides weak atomicity (THIS operation only is atomic).
        // .load() is a member function of std::atomic, that allows us to read the variable we initialized with std::atomic.
        std::uint64_t tail = m_reader_tail;
        if (tail == m_cached_head)
        {
            // if the tail catches up to our cached head, then we need to fetch the NEW head.
            // std::memory_order_acquire GUARANTEES when we have the memory address to the NEW head, that NO
            // memory reads or writes can be made to it.
            m_cached_head = m_head.load(std::memory_order_acquire);
            // now if it's STILL the same, then we return; there is no new data.
            if (tail == m_cached_head)
            {
                return {};
            }
        }
        // grab the next slot, and read the packet length from its header (first 8 bytes).
        std::byte*    slot_bytes = slot_start(tail);
        std::uint64_t length;
        std::memcpy(&length, slot_bytes, sizeof(length));
        // return the pointer & length.
        return {slot_bytes + SLOT_HEADER_SIZE, length};
    }

    // the way the flow works is:
    // - peek() retrieves the next available packet.
    // - we have a process_packet (in the main function) that actually reads it, and everything else needed.
    // - finally, this function "spsc_reader_release" will RELEASE the lock, and ADVANCE the tail.
    // it's essentially to free the tail, and advance it +=1.

    // .store - apart of std::atomic, for atomic stores
    // .load() - apart of std::atomic, for atomic writes. we add 1 to the current value we read

    // std::memory_order_release is simple, just states that all work BEFORE this store (the locks that we have) MUST
    // be FINISHED, before this line can run.
    void spsc_reader_release() noexcept
    {
        m_reader_tail = m_reader_tail + 1;
        m_tail.store(m_reader_tail, std::memory_order_release);
    }

  private:
    [[nodiscard]] std::byte* slot_start(std::uint64_t index) const noexcept { return m_slots + slot(index) * m_slot_size; }

  // creating the head and tail pointers, on their OWN cache line.

  // even though we don't need locks on these two variables (because we only have ONE write thread, the other one is JUST reeading)
  // we want to use std::atomic because we want to make sure that reads are CLEAN. Because they are multi-level reads on the hardware level,
  // we want to avoid partial reads or any undefined behaviour.

  // So we are avoiding DATA RACES.
  // This ensures 1. no torn reads (partial reads), 2. no compiler caching (must re-read), 3. uses release/acquire.

  // because we are going to compare (tail == head) to check if there are packets or not to read, so we MUST make FRESH reads each time!
  // if also ensures we don't read OLD data in the packet buffer ever.

    // these are the indicies for the tail and head.
    alignas(kFalseSharingAlign) std::atomic<std::uint64_t> m_head{0};
    alignas(kFalseSharingAlign) std::atomic<std::uint64_t> m_tail{0};

    alignas(kFalseSharingAlign) std::uint64_t m_writer_head{0};
    std::uint64_t                             m_cached_tail{0};

    alignas(kFalseSharingAlign) std::uint64_t m_reader_tail{0};
    std::uint64_t                             m_cached_head{0};

    // ptr to the START of the slots
    alignas(kFalseSharingAlign) std::byte* m_slots{nullptr};

    // only variable INITIALIZATION for the # of slots, mask value (N-1, to get slots), and slot size
    // these are UPDATED/SET when the constructor is called!
    std::size_t m_slot_count{0};
    std::size_t m_mask{0};
    std::size_t m_slot_size{0};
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
//     [[nodiscard]] static constexpr std::size_t bytes_required(std::size_t slot_size) noexcept;
//     PacketRing(std::span<std::byte> memory, std::size_t slot_size);
//
//     [[nodiscard]] static constexpr std::size_t slot_count() noexcept { return N; }
//     [[nodiscard]] static constexpr std::size_t slot(std::uint64_t index) noexcept { return index & (N - 1); }
//     ...
//     // the whole body moves into this header: templates must be visible where they're used.
// };
//
// usage:  mm::ring::PacketRing<mm::RING_SLOTS> ring{memory, mm::SLOT_SIZE};
} // namespace mm::ring
