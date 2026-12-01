/*
 * main: entry point. Runs startup(), opens the input socket, then spins on
 * receive() forever. A startup failure (e.g. the port is already taken) is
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
 *   +---- (not used yet) <--------+
 */
#include "main/main.hpp"

#include "input/input.hpp"

#include <exception>
#include <iostream>

namespace mm
{
void startup(PacketBuffer& buffer)
{
    // TODO: replace with the ring buffer once it exists.
    // warmup for memory pages (getting them in the TLB).
    buffer.fill(std::byte{0});
}
} // namespace mm

int main()
{
    // TODO: make separate processes later. one with kernel bypass, one with recvfrom.
    static mm::PacketBuffer buffer;

    try
    {
        // pre-allocate buffer (warmup), bind socket
        mm::startup(buffer);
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
        }
    }
    catch (const std::exception& e)
    {
        std::cerr << "startup failed: " << e.what() << '\n';
        return 1;
    }
}
