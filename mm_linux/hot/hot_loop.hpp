/*
 * hot/hot_loop: the HOT_LOOP_THREAD's loop. Reads packets out of the SPSC ring in
 * order and applies them to the books; nothing else runs on its core.
 *
 *   +--> packet = ring.spsc_reader_peek()
 *   |        |
 *   |        +-- ring empty ........ stop requested? -> return alert
 *   |        |
 *   |        +-- process_packet(packet, market)      parsed in place, in the ring slot
 *   |               false .......... alert   (messages before the bad one stay applied)
 *   |        ring.spsc_reader_release()                (IO thread may reuse the slot)
 *   +-------+
 *
 * Runs until stop is requested and the ring is empty; returns the alert.
 * alert is sticky: false until the first bad packet, then true until the loop
 * returns it. stop is only checked when the ring is empty, so the loop drains every
 * packet the IO thread committed before it returns.
 */
#pragma once

#include "book/market.hpp"
#include "ring/ring.hpp"

#include <stop_token>

namespace mm::hot
{
[[nodiscard]] bool hot_loop(ring::PacketRing& ring, book::Market& market, std::stop_token stop) noexcept;
} // namespace mm::hot
