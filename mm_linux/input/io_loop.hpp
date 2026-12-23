/*
 * input/io_loop: the IO_THREAD's loop. Busy-polls the socket and writes every packet
 * into the SPSC ring for the HOT_LOOP_THREAD; nothing else runs on its core.
 *
 *   +--> frame = ring.spsc_writer_frame()
 *   |        |
 *   |        +-- ring full: discard()   a packet was waiting -> dropped, alert
 *   |        |
 *   |        +-- packet = receive(frame)
 *   |               not empty ........ spsc_writer_commit(packet.size())   (hot thread can see it)
 *   |               empty ............ stop requested? -> return alert
 *   +-------+
 *
 * receive() returns an empty span for "nothing waiting", and also for a 0-byte packet,
 * an oversized packet and a socket error: those are skipped without an alert, TODO(#43).
 *
 * Runs until stop is requested and nothing is being committed; returns the alert.
 * alert is sticky: false until the first drop, then true until the loop returns it.
 * stop is never checked after a committed packet, so a packet in flight never pays
 * for it. With AF_XDP this loop becomes "poll the RX ring" (#40); the ring and the hot
 * loop don't change.
 */
#pragma once

#include "input/input.hpp"
#include "ring/ring.hpp"

#include <stop_token>

namespace mm::input
{
[[nodiscard]] bool io_loop(UDP_Receiver& receiver, ring::PacketRing& ring, std::stop_token stop) noexcept;
} // namespace mm::input
