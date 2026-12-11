/*
 * main: entry point. Runs startup(), maps the hugepage region, opens the input
 * socket, then spins on receive() forever. A startup failure (e.g. the port is already taken) is
 * reported and the process exits before the loop; inside the loop nothing throws.
 *
 *   startup ok? --no--> print error, exit 1
 *        |
 *       yes
 *        v
 *   +--> receive(buffer) --empty--+
 *   |         |                   |
 *   |      packet                 |
 *   |         v                   |
 *   +---- process_packet() <------+
 */
#include "main/main.hpp"

#include "book/market.hpp"
#include "input/input.hpp"
#include "itch/itch.hpp"
#include "memory/memory.hpp"
#include "platform/thread.hpp"
#include "ring/ring.hpp"

#include <exception>
#include <iostream>

namespace mm
{
void startup()
{
    // these two functions are in their OWN function because we are not concerned
    // with the destructor running for them. we are not holding any reference
    // when these functions end so their effect on memory is already done.
    platform::pin_current_thread(HOT_CORE); // pin first: everything below (and the hugepage) is touched from the hot core
    memory::lock_all_memory(); // lock memory (no page faults!)
    memory::prefault_stack<STACK_PREFAULT_SIZE>(); // map addresses in the TLB
}
} // namespace mm

int main()
{
    // TODO: make separate processes later. one with kernel bypass, one with recvfrom. The kernel bypass will be the main logic
    // and we need to implement **Multicast UDP**.
    try
    {
        // pre-allocate buffer (warmup), bind socket
        mm::startup();
        // create hugepages array. must be IN the main loop as we hold a REFERENCE to it,
        // and cannot let the DESTRUCTOR be called.
        mm::memory::HugePageRegion hugepages{mm::HOT_REGION_SIZE};
        mm::memory::HugepageAllocator allocator{hugepages.bytes()};
//============================================================================================================
        // TODO(#40): replace this single packet buffer with the ring buffer.
        //
        // PLACEHOLDER. we don't have a ring buffer yet, so ONE 2048-byte slot stands in for it:
        //   buffer = the first 2048 bytes of the hugepage (a view, nothing is allocated or copied).
        //   recvfrom writes each packet into it, process_packet reads it in place, and the
        //   next packet OVERWRITES it. fine for now: one packet in flight, fully parsed before the next.
        //
        //   today:   hugepage [ slot | ........................ rest of 1 GB ........ ]
        //                       ^ every packet, every time
        //
        //   ring:    hugepage [ slot 0 | slot 1 | slot 2 | ... | slot N-1 | ... rest ... ]
        //                       ^ read            ^ write   (both advance and wrap)
        //
        // the ring = N of these 2048-byte slots + read/write indices, carved from the SAME hugepage.
        // needed once packets must be held or queued: AF_XDP (the NIC fills slots ahead of us),
        // A/B arbitration (#41 holds packets across a gap), or handing packets to another core.
        mm::PacketBuffer buffer = allocator.allocate_memory(mm::PACKET_BUFFER_SIZE).first<mm::PACKET_BUFFER_SIZE>();
//============================================================================================================
        // the ring's slots, laid out right after the placeholder buffer in the hugepage.
        // TODO(#40): once a writer thread fills the ring (fake NIC / AF_XDP), the loop becomes
        // spsc_reader_peek() -> process_packet() -> spsc_reader_release() and buffer goes away.
        // TODO: remove [[maybe_unused]] once the loop uses the ring.
        [[maybe_unused]] mm::ring::PacketRing ring{
            allocator.allocate_memory(mm::ring::PacketRing::bytes_required(mm::RING_SLOTS, mm::SLOT_SIZE)), mm::RING_SLOTS,
            mm::SLOT_SIZE};
        // TODO(#47): remove [[maybe_unused]] once the hot loop drives the books.
        [[maybe_unused]] mm::book::Market market{allocator, mm::STOCKS, mm::MAX_ORDER_REF};
        mm::input::UDP_Receiver input{mm::INPUT_PORT};

        while (true)
        {
            // busy-poll receiving packets.
            auto packet = input.receive(buffer);
            if (packet.empty())
            {
                continue;
            }
            // do something with packet?
            // TODO: count failed packets instead of ignoring them.
            // TODO: remove [[maybe_unused]] once these are used.
            [[maybe_unused]] bool parsed = mm::itch::process_packet(packet);
        }
    }
    catch (const std::exception& e)
    {
        std::cerr << "startup failed: " << e.what() << '\n';
        return 1;
    }
}
