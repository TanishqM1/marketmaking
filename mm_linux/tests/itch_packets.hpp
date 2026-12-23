/*
 * itch_packets: test-only builders for MoldUDP64 packets and ITCH messages, shared by
 * itch_test and pipeline_test.
 *
 * Builders write big-endian bytes exactly as they appear on the wire:
 *
 *   message('A', locate, ts) + be64(ref) + 'B' + be32(shares) + stock + be32(price)
 *        |
 *   mold_packet(seq, {msg, msg, ...})  ->  the bytes of one UDP packet
 *
 * Order builders put every message on locate 7; at_locate() moves one elsewhere.
 */
#pragma once

#include <cstddef>
#include <cstdint>
#include <string_view>
#include <vector>

namespace mm::test
{
using Bytes = std::vector<std::byte>;

inline void put_be(Bytes& out, std::uint64_t value, std::size_t width)
{
    for (std::size_t i = 0; i < width; ++i)
    {
        out.push_back(static_cast<std::byte>(value >> (8 * (width - 1 - i))));
    }
}

inline void put_char(Bytes& out, char c)
{
    out.push_back(static_cast<std::byte>(c));
}

inline void put_text(Bytes& out, std::string_view text, std::size_t width)
{
    for (std::size_t i = 0; i < width; ++i)
    {
        put_char(out, i < text.size() ? text[i] : ' ');
    }
}

inline Bytes message(char type, std::uint16_t locate, std::uint64_t timestamp)
{
    Bytes out;
    put_char(out, type);
    put_be(out, locate, 2);
    put_be(out, 0, 2);
    put_be(out, timestamp, 6);
    return out;
}

inline Bytes add_order(std::uint64_t ref, char side, std::uint32_t shares, std::uint32_t price)
{
    Bytes out = message('A', 7, 34'200'000'000'000);
    put_be(out, ref, 8);
    put_char(out, side);
    put_be(out, shares, 4);
    put_text(out, "AAPL", 8);
    put_be(out, price, 4);
    return out;
}

inline Bytes order_delete(std::uint64_t ref)
{
    Bytes out = message('D', 7, 1);
    put_be(out, ref, 8);
    return out;
}

inline Bytes add_order_with_mpid(std::uint64_t ref, char side, std::uint32_t shares, std::uint32_t price)
{
    Bytes out = add_order(ref, side, shares, price);
    out[0]    = static_cast<std::byte>('F');
    put_text(out, "GSCO", 4);
    return out;
}

inline Bytes order_executed(std::uint64_t ref, std::uint32_t shares)
{
    Bytes out = message('E', 7, 1);
    put_be(out, ref, 8);
    put_be(out, shares, 4);
    put_be(out, 555, 8);
    return out;
}

inline Bytes order_executed_with_price(std::uint64_t ref, std::uint32_t shares, std::uint32_t price)
{
    Bytes out = message('C', 7, 1);
    put_be(out, ref, 8);
    put_be(out, shares, 4);
    put_be(out, 556, 8);
    put_char(out, 'Y');
    put_be(out, price, 4);
    return out;
}

inline Bytes order_cancel(std::uint64_t ref, std::uint32_t shares)
{
    Bytes out = message('X', 7, 1);
    put_be(out, ref, 8);
    put_be(out, shares, 4);
    return out;
}

inline Bytes order_replace(std::uint64_t old_ref, std::uint64_t new_ref, std::uint32_t shares, std::uint32_t price)
{
    Bytes out = message('U', 7, 1);
    put_be(out, old_ref, 8);
    put_be(out, new_ref, 8);
    put_be(out, shares, 4);
    put_be(out, price, 4);
    return out;
}

inline Bytes at_locate(Bytes m, std::uint16_t locate)
{
    m[1] = static_cast<std::byte>(locate >> 8);
    m[2] = static_cast<std::byte>(locate & 0xFF);
    return m;
}

inline Bytes mold_packet(std::uint64_t seq, const std::vector<Bytes>& messages)
{
    Bytes out;
    put_text(out, "SESSION001", 10);
    put_be(out, seq, 8);
    put_be(out, messages.size(), 2);
    for (const Bytes& m : messages)
    {
        put_be(out, m.size(), 2);
        out.insert(out.end(), m.begin(), m.end());
    }
    return out;
}
} // namespace mm::test
