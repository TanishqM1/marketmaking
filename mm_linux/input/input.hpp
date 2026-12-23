/*
 * input: the kernel-socket receive path (the "recvfrom" baseline).
 *
 * UDP_Receiver opens a UDP socket and binds it to a port. Packets that arrive on
 * that port are queued by the kernel in the socket's receive buffer. receive()
 * calls recvfrom(), which copies one packet from the kernel into a buffer the
 * caller owns (userspace memory), and returns a span {pointer, length} over the
 * bytes that were written. The socket never owns packet memory: whoever calls
 * receive() decides where packets land. The IO_THREAD (input/io_loop) passes a ring
 * frame; the AF_XDP path will hand back spans into its UMEM instead of copying.
 * discard() reads the next packet into nothing (a 0-byte read consumes a whole UDP
 * packet) and says whether one was waiting: how the IO thread drops a packet when the
 * ring is full, without copying it anywhere.
 *
 *   sender --UDP--> NIC --> kernel socket buffer (SO_RCVBUF)
 *                                   |
 *                                   |  recvfrom(): copy kernel -> user
 *                                   v
 *                         caller's buffer [ ring frame ]
 *                                   |
 *                                   v
 *                   span<const byte>{ buffer.data(), n }
 */
#pragma once

#include <cstddef>
#include <cstdint>
#include <span>

namespace mm::input
{
class UDP_Receiver
{
  public:
    // constructor, destructor
    // explicit -> stops implicit conversion (e.g. UDP_Receiver r = 30001;); forces correct types to be passed in !
    explicit UDP_Receiver(std::uint16_t port);
    ~UDP_Receiver();

    // these two lines ensure that the constructor can NEVER be copied. Otherwise there's an error (two sockets, same port).
    // we don't really need it, it's more for code safety. It literally DELETES the constructor function from the class.
      // UDP_Receiver(const UDP_Receiver&)            = delete;
      // UDP_Receiver& operator=(const UDP_Receiver&) = delete;

    // receive function, cannot discard the <span> that's returned!
    [[nodiscard]] std::span<const std::byte> receive(std::span<std::byte> buffer) noexcept;
    [[nodiscard]] bool                       discard() noexcept;

  private:
    // default socket, error if not overridden.
    int m_sockfd{-1};
};
} // namespace mm::input
