/*
 * hot/hot_loop: the HOT_LOOP_THREAD's loop. Reads packets out of the SPSC ring in
 * order and applies them to the books; nothing else runs on its core.
 *
 *   +--> packet = ring.spsc_reader_peek()
 *   |        |
 *   |        +-- ring empty ........ stop requested? -> return
 *   |        |
 *   |        +-- process_packet(packet, market)      parsed in place, in the ring slot
 *   |               false .......... bad packet: the messages before the bad one stay
 *   |                                applied (TODO(#41), TODO(#43))
 *   |        ring.spsc_reader_release()                (IO thread may reuse the slot)
 *   +-------+
 *
 * Runs until stop is requested and the ring is empty. stop is only checked when the ring is empty, so the loop drains every
 * packet the IO thread committed before it returns.
 */
#pragma once

#include "book/market.hpp"
#include "ring/ring.hpp"

#include <stop_token>

namespace mm::hot
{
void hot_loop(ring::PacketRing& ring, book::Market& market, std::stop_token stop) noexcept;
} // namespace mm::hot
