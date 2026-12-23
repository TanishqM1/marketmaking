/*
 * hot/hot_loop: hot_loop implementation (see hot_loop.hpp for the flow).
 */
#include "hot/hot_loop.hpp"

#include "itch/itch.hpp"

namespace mm::hot
{
    // generally just start the hot loop based on a ring <-> market params.
    // between each decode, we need to check the "turn off" symbol
    // we need to skip ghost packets, and STOP on errored packets (TODO gap recovery)
bool hot_loop(ring::PacketRing& ring, book::Market& market, std::stop_token stop) noexcept
{
    bool alert = false;
    while (true)
    {
        std::span<const std::byte> packet = ring.spsc_reader_peek();
        if (packet.empty())
        {
            if (stop.stop_requested())
            {
                return alert;
            }
            continue;
        }
        if (!itch::process_packet(packet, market)) [[unlikely]]
        {
            // TODO(#41): a bad packet means lost data (the messages after the bad one) -> gap recovery.
            // TODO(#43): send a bad-packet event to the telemetry thread instead of a sticky flag.
            alert = true;
        }
        ring.spsc_reader_release();
    }
}
} // namespace mm::hot
