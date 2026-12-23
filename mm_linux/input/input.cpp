/*
 * input: UDP_Receiver implementation.
 *
 * Constructor (startup, may throw):  socket() -> bind(0.0.0.0:port)
 * receive()   (hot path, never throws): recvfrom() one packet into the caller's
 * buffer. MSG_DONTWAIT makes it return at once instead of sleeping, so the caller
 * busy-polls. It returns an empty span when there is nothing usable: no packet
 * waiting (EAGAIN), an error, or a packet bigger than the buffer (MSG_TRUNC makes
 * the kernel report the packet's real length, so a cut-off packet is caught
 * instead of silently half-parsed).
 *
 *   recvfrom(fd, buffer, size, MSG_DONTWAIT | MSG_TRUNC)
 *        |
 *        +-- n < 0            -> {}            (nothing waiting / error)
 *        +-- n > buffer size  -> {}            (truncated, dropped)
 *        +-- otherwise        -> {buffer, n}
 *
 * discard()   (hot path, never throws): recvfrom(fd, nullptr, 0, MSG_DONTWAIT | MSG_TRUNC)
 *        +-- n >= 0  -> true    a packet was waiting and is gone (n = its real size)
 *        +-- n < 0   -> false   nothing waiting / error
 */
#include "input/input.hpp"

#include <cerrno>
#include <netinet/in.h>
#include <sys/socket.h>
#include <system_error>
#include <unistd.h>

namespace mm::input
{
    // constructor
UDP_Receiver::UDP_Receiver(std::uint16_t port)
{
    // AF_INET -> default placeholder for IPv4. Superseded by AF_XDP (specific to kernel bypass).
    // SOCK_DGRAM -> default placeholder for how data is delivered. DGRAM = one UDP packet at a time, no connection.
    // 0 -> placeholder for default protocol, UDP in this case.
    m_sockfd = ::socket(AF_INET, SOCK_DGRAM, 0);
    if (m_sockfd < 0)
    {
        throw std::system_error(errno, std::generic_category(), "socket");
    }

    sockaddr_in address{}; // IPv4 address struct
    address.sin_family      = AF_INET; // struct metadata for IPv4
    address.sin_addr.s_addr = htonl(INADDR_ANY); // accept incoming data on any interface 
    address.sin_port        = htons(port); // choose port

    // reinterpret_cast is just low level casting method
    // casting the struct into the sockaddr type. (socket.h library)
    // sizeof(address) is the size of the struct, returning <0 ONLY if it's unsuccessful. 
    if (::bind(m_sockfd, reinterpret_cast<const sockaddr*>(&address), sizeof(address)) < 0)
    {
        int error = errno;
        ::close(m_sockfd);
        throw std::system_error(error, std::generic_category(), "bind");
    }
    // bind() succeeded: the socket is now bound to the port.
}

// destructor, where m_sockfd is a file descriptor, where <0 is not a valid socket #.
UDP_Receiver::~UDP_Receiver()
{
    if (m_sockfd >= 0)
    {
        ::close(m_sockfd);
    }
}

// 
std::span<const std::byte> UDP_Receiver::receive(std::span<std::byte> buffer) noexcept
{
    // returns the # of bytes in the incoming packet.
    // m_sockfd -> what socket to read from
    // buffer.data -> where to store the packet (from std::span)
    // buffer.size -> max size that is writeable (from std::span)
    // nullptr -> discard sender information, we don't need it.
    ssize_t n = ::recvfrom(m_sockfd, buffer.data(), buffer.size(), MSG_DONTWAIT | MSG_TRUNC, nullptr, nullptr);
    // failure only path.
    if (n < 0) [[unlikely]]
    {
        return {};
    }

    // drop remaining packet.
    if (static_cast<std::size_t>(n) > buffer.size()) [[unlikely]]
    {
        return {};
    }
    // returns a span of <ptr to data, size of data>
    return {buffer.data(), static_cast<std::size_t>(n)};
}

bool UDP_Receiver::discard() noexcept
{
    return ::recvfrom(m_sockfd, nullptr, 0, MSG_DONTWAIT | MSG_TRUNC, nullptr, nullptr) >= 0;
}
}
