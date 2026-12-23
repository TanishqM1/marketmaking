/*
 * pipeline: starts and stops the two worker threads. main() and pipeline_test both
 * drive it, so the wiring that runs in production is the wiring that's tested.
 *
 *   Pipeline{receiver, ring, market, io_core, hot_core}
 *     +-- IO_THREAD:        pin itself to io_core,  name itself, run io_loop  until stopped
 *     +-- HOT_LOOP_THREAD:  pin itself to hot_core, name itself, run hot_loop until stopped
 *
 *   stop()  ->  stop IO, join  ->  stop hot (drains the ring), join
 *               IO first, so nothing new enters the ring while the hot loop drains it.
 *
 * Each thread pins itself before it touches anything. Until then it runs on its
 * creator's core (a new thread inherits the creator's affinity), so the constructor
 * returns before the threads are pinned; main then sleeps in sigwait and they get a
 * core at once. A pin or name failure inside a thread ends the process
 * (std::terminate: an exception that escapes a thread aborts), before any trading.
 *
 * The destructor does the same as stop(), so an exception that skips stop() still shuts
 * down in the right order: a jthread's destructor requests stop and joins, and members are
 * destroyed in reverse declaration order, so m_io_thread (declared last) goes first.
 */
#pragma once

#include "book/market.hpp"
#include "input/input.hpp"
#include "ring/ring.hpp"

#include <thread>

namespace mm::pipeline
{
class Pipeline
{
  public:
  // constructor, ensure copy semantics are DISABLED.
    Pipeline(input::UDP_Receiver& receiver, ring::PacketRing& ring, book::Market& market, unsigned io_core,
             unsigned hot_core);

    Pipeline(const Pipeline&)            = delete;
    Pipeline& operator=(const Pipeline&) = delete;

    void stop();

    // reference to alerts from io and hot threads, as well as references to each one of them 
    // (this works for single-strategy setups).
  private:
    std::jthread m_hot_thread;
    std::jthread m_io_thread;
};
} // namespace mm::pipeline
