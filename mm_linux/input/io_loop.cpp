/*
 * input/io_loop: io_loop implementation (see io_loop.hpp for the flow).
 *
 * Ring full: the packet still has to be read out of the kernel to drop it, or it
 * sits in the socket buffer ahead of newer ones. discard() reads it into nothing
 * (no copy). A dropped packet is a sequence gap for the book.
 *
 * stop is checked on every path except a committed packet, so a socket that keeps
 * failing (empty span every time) can't keep the loop from returning.
 */
#include "input/io_loop.hpp"

namespace mm::input
{
    // starting the producer thread (I/O work)
    // we need a receiver (port/socket), the ring buffer it will write into, and a stop flag that we must respect.
bool io_loop(UDP_Receiver& receiver, ring::PacketRing& ring, std::stop_token stop) noexcept
{
    bool alert = false;
    while (true)
    {
        // fetch the next available frame. unless it's empty (in which canse we just end the progrma and go into error handling / recovery)
        std::span<std::byte> frame = ring.spsc_writer_frame();
        if (frame.empty()) [[unlikely]]
        {
            if (receiver.discard())
            {
                // if the ring is full
                // TODO(#41): a dropped packet is a sequence gap -> gap recovery.
                // TODO(#43): send a drop event to the telemetry thread instead of a sticky flag.
                alert = true;
            }
            // if a stop was requested
            if (stop.stop_requested())
            {
                return alert;
            }
            continue;
        }

        // otherwise we receieve the packet (recvfrom lol) into the correct buffer frame. (THIS IS THE WRITE!)
        std::span<const std::byte> packet = receiver.receive(frame);

        // one the packet was copied into the buffer frame, we can fill in the slot for it's size
        // we need to do this so the reader knows how much to read in the frame..
        if (!packet.empty())
        {
            ring.spsc_writer_commit(packet.size());
            continue;
        }
        // TODO(#43): an empty span is also a 0-byte packet, an oversized one or a socket error; report those.
        if (stop.stop_requested())
        {
            return alert;
        }
    }
}
} // namespace mm::input
