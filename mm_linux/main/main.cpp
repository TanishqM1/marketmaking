/*
 * main: entry point. main() itself has NO loop: it sets everything up, starts two
 * threads that do all the work, sleeps until Ctrl-C / kill, then stops them.
 *
 *   main()                                   the work (pipeline/ starts these)
 *   ──────                                   ─────────────────────────────────
 *   1. block_signals                         IO_THREAD (core 2), loops forever:
 *   2. startup(), build hugepage, ring,        recvfrom -> ring slot -> commit
 *      books, socket                                       │ ring
 *   3. Pipeline{...}  ───── starts ────►     HOT_LOOP_THREAD (core 1), loops forever:
 *   4. wait_for_stop_signal   (asleep)         peek -> process_packet -> books -> release
 *   5. pipeline.stop() ───── stops ─────►    both loops return
 *   6. return 0
 *
 * 1. Ctrl-C (SIGINT) and kill (SIGTERM) are blocked first, so they wait as "pending"
 *    instead of killing the process, and the two threads (created later) inherit the
 *    block: only main ever receives them.
 * 2. Setup runs pinned to HOT_CORE so the hot memory is first touched from the hot core
 *    (on a multi-socket box that puts it on the hot core's NUMA node, #39); then main
 *    moves itself to MAIN_CORE. mlockall(MCL_FUTURE) runs before the threads exist, so
 *    their stacks are locked and filled in as they're created: no page faults later.
 *    The ring and the market are built inside the hugepage (allocator.construct), not on
 *    main's stack: the threads read their head / tail / table pointers on every packet.
 * 4. sigwait sleeps (no CPU) until one of those signals arrives, then unblocks them, so
 *    a second Ctrl-C kills the process if stopping ever hangs.
 *
 * A failure is printed and main returns 1: "startup failed" before the threads run (e.g. the
 * port is already taken), "shutdown failed" after (waiting for the signal, or joining the threads).
 * Either way ~Pipeline() has already stopped the threads by the time the catch runs.
 */
#include "main/main.hpp"

#include "book/market.hpp"
#include "input/input.hpp"
#include "memory/memory.hpp"
#include "pipeline/pipeline.hpp"
#include "platform/signals.hpp"
#include "platform/thread.hpp"
#include "ring/ring.hpp"

#include <cstddef>
#include <exception>
#include <iostream>
#include <span>

namespace mm
{
void startup()
{
    // these two functions are in their OWN function because we are not concerned
    // with the destructor running for them. we are not holding any reference
    // when these functions end so their effect on memory is already done.
    platform::pin_current_thread(HOT_CORE); // pin first: everything below (and the hugepage) is touched from the hot core
    memory::lock_all_memory(); // lock memory (no page faults!)
}
} // namespace mm

int main()
{
    // TODO(#59, #60): make separate processes later. one with kernel bypass, one with recvfrom. The kernel bypass will be the main logic
    // and we need to implement **Multicast UDP**.
    bool started = false;
    try
    {
        // creates all different types of stop signals we'll need
        // and then blocks them for killing the process during startup.
        sigset_t stop_signals = mm::platform::make_stop_signal_set();
        mm::platform::block_signals(stop_signals);

        // pin to the hot core + lock memory
        mm::startup();
        // create hugepages array. must be IN main's scope as we hold a REFERENCE to it,
        // and cannot let the DESTRUCTOR be called.
        mm::memory::HugePageRegion hugepages{mm::HOT_REGION_SIZE};
        mm::memory::HugepageAllocator allocator{hugepages.bytes()};

        std::span<std::byte> ring_slots =
            allocator.allocate_memory(mm::ring::PacketRing::bytes_required(mm::RING_SLOTS, mm::SLOT_SIZE));
        mm::ring::PacketRing& ring   = allocator.construct<mm::ring::PacketRing>(ring_slots, mm::RING_SLOTS, mm::SLOT_SIZE);
        mm::book::Market&     market = allocator.construct<mm::book::Market>(allocator, mm::STOCKS);
        mm::input::UDP_Receiver input{mm::INPUT_PORT};

        // pin main thread
        mm::platform::pin_current_thread(mm::MAIN_CORE);

        // make new threads, (pipeline pin thems to respective cores)
        mm::pipeline::Pipeline pipeline{input, ring, market, mm::IO_CORE, mm::HOT_CORE};
        started = true;
        // enable the stop signals from actually killing the process.
        mm::platform::wait_for_stop_signal(stop_signals);
        // once there is a stop signal on the main thread (which otherwise is asleep)
        // then we teardown, stop pipeline and end process.
        pipeline.stop();
        return 0;
    }
    catch (const std::exception& e)
    {
        if (started)
        {
            std::cerr << "shutdown failed: " << e.what() << '\n';
        }
        else
        {
            std::cerr << "startup failed: " << e.what() << '\n';
        }
        return 1;
    }
}
