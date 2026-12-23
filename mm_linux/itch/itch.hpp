/*
 * itch: MoldUDP64 framing + ITCH 5.0 decoding.
 *
 * One UDP packet is one MoldUDP64 packet: a 20-byte header, then message_count
 * messages, each prefixed by its 2-byte big-endian length. process_packet()
 * bounds-checks the framing and hands each message to process_message(), which
 * checks the framed length against the type's spec length (expected_length), then
 * switches on the type byte and calls a pure decoder (bytes -> Fields struct).
 * Types we don't use are skipped by their framed length. Nothing here throws or
 * allocates; a bad packet makes it return false.
 *
 * Order messages are applied to the stock's book through Market:
 *
 *   message --locate--> market.book(locate) --nullptr (not traded)--> skip, body never decoded
 *                                 |
 *                               Book*
 *                                 v
 *        A / F  ->  add(NewOrder)            'B' / 'S'  ->  book::Side
 *        E / C / X  ->  reduce(ref, shares)  C reduces at the order's own price, not the trade price
 *        D  ->  remove(ref)
 *        U  ->  replace(ReplaceOrder)        new ref goes to the back of its level
 *
 *   MoldUDP64 packet
 *   +-----------+---------+---------+-----+--------+-----+--------+----
 *   | session   | seq     | count   | len | msg 1  | len | msg 2  | ...
 *   | 10 bytes  | 8 bytes | 2 bytes |  2  |        |  2  |        |
 *   +-----------+---------+---------+-----+--------+-----+--------+----
 *   0           10        18        20
 *
 *   ITCH message (every type starts with the same 11 bytes)
 *   +------+--------------+-----------------+-----------+-----------------
 *   | type | stock_locate | tracking_number | timestamp | type-specific...
 *   |  1   |      2       |        2        |  6 (ns)   |
 *   +------+--------------+-----------------+-----------+-----------------
 *   0      1              3                 5           11
 *
 * All integers on the wire are big-endian; prices are uint32 with 4 implied
 * decimals ($12.3400 -> 123400). Offsets structs give where each field starts;
 * Fields structs hold the decoded values the book needs.
 */
#pragma once

#include "book/market.hpp"

#include <array>
#include <bit>
#include <cstddef>
#include <cstdint>
#include <cstring>
#include <span>

namespace mm::itch
{
static_assert(std::endian::native == std::endian::little);

// these inline functions (used inline to avoid function overhead, for performance) are used to read big endian.
// load temp variable into register, memcpy into temp from data, then byteswap & return.
inline std::uint16_t read_be16(const std::byte* data, std::size_t offset) noexcept
{
    std::uint16_t temp;
    std::memcpy(&temp, &data[offset], sizeof(temp));
    return std::byteswap(temp);
}

inline std::uint32_t read_be32(const std::byte* data, std::size_t offset) noexcept
{
    std::uint32_t temp;
    std::memcpy(&temp, &data[offset], sizeof(temp));
    return std::byteswap(temp);
}

inline std::uint64_t read_be48(const std::byte* data, std::size_t offset) noexcept
{
    std::uint64_t temp = 0;
    std::memcpy(reinterpret_cast<std::byte*>(&temp) + 2, &data[offset], 6);
    return std::byteswap(temp);
}

inline std::uint64_t read_be64(const std::byte* data, std::size_t offset) noexcept
{
    std::uint64_t temp;
    std::memcpy(&temp, &data[offset], sizeof(temp));
    return std::byteswap(temp);
}

enum class Side : char
{
    Buy  = 'B',
    Sell = 'S',
};

// MoldUDP64
// length is two bytes
inline constexpr std::size_t   MOLD_LENGTH_PREFIX  = 2;
// end of sessuon code.
inline constexpr std::uint16_t MOLD_END_OF_SESSION = 0xFFFF;

struct MoldHeaderOffsets
{
    static constexpr std::size_t session         = 0;
    static constexpr std::size_t sequence_number = 10;
    static constexpr std::size_t message_count   = 18;

    static constexpr std::size_t size = 20;
};

struct MoldHeaderFields
{
    std::uint64_t sequence_number;
    std::uint16_t message_count;
};

// ITCH common header

struct MessageHeaderOffsets
{
    static constexpr std::size_t type            = 0;
    static constexpr std::size_t stock_locate    = 1;
    static constexpr std::size_t tracking_number = 3;
    static constexpr std::size_t timestamp       = 5;

    static constexpr std::size_t size = 11;
};

struct MessageHeaderFields
{
    std::uint64_t timestamp;
    std::uint16_t stock_locate;
    char          type;
};

// (A) Add Order

struct AddOrderOffsets
{
    static constexpr char type = 'A';

    static constexpr std::size_t order_ref = 11;
    static constexpr std::size_t side      = 19;
    static constexpr std::size_t shares    = 20;
    static constexpr std::size_t stock     = 24;
    static constexpr std::size_t price     = 32;

    static constexpr std::size_t length = 36;
};

struct AddOrderFields
{
    std::uint64_t order_ref;
    std::uint32_t shares;
    std::uint32_t price;
    Side          side;
};

// (F) Add Order with MPID

struct AddOrderWithMpidOffsets
{
    static constexpr char type = 'F';

    static constexpr std::size_t order_ref = AddOrderOffsets::order_ref;
    static constexpr std::size_t side      = AddOrderOffsets::side;
    static constexpr std::size_t shares    = AddOrderOffsets::shares;
    static constexpr std::size_t stock     = AddOrderOffsets::stock;
    static constexpr std::size_t price     = AddOrderOffsets::price;
    static constexpr std::size_t mpid      = 36;

    static constexpr std::size_t length = 40;
};

using AddOrderWithMpidFields = AddOrderFields;

// (E) Order Executed

struct OrderExecutedOffsets
{
    static constexpr char type = 'E';

    static constexpr std::size_t order_ref       = 11;
    static constexpr std::size_t executed_shares = 19;
    static constexpr std::size_t match_number    = 23;

    static constexpr std::size_t length = 31;
};

struct OrderExecutedFields
{
    std::uint64_t order_ref;
    std::uint32_t executed_shares;
};

// (C) Order Executed With Price

struct OrderExecutedWithPriceOffsets
{
    static constexpr char type = 'C';

    static constexpr std::size_t order_ref       = 11;
    static constexpr std::size_t executed_shares = 19;
    static constexpr std::size_t match_number    = 23;
    static constexpr std::size_t printable       = 31;
    static constexpr std::size_t execution_price = 32;

    static constexpr std::size_t length = 36;
};

struct OrderExecutedWithPriceFields
{
    std::uint64_t order_ref;
    std::uint32_t executed_shares;
    std::uint32_t execution_price;
    bool          printable;
};

// (X) Order Cancel

struct OrderCancelOffsets
{
    static constexpr char type = 'X';

    static constexpr std::size_t order_ref        = 11;
    static constexpr std::size_t cancelled_shares = 19;

    static constexpr std::size_t length = 23;
};

struct OrderCancelFields
{
    std::uint64_t order_ref;
    std::uint32_t cancelled_shares;
};

// (D) Order Delete

struct OrderDeleteOffsets
{
    static constexpr char type = 'D';

    static constexpr std::size_t order_ref = 11;

    static constexpr std::size_t length = 19;
};

struct OrderDeleteFields
{
    std::uint64_t order_ref;
};

// (U) Order Replace

struct OrderReplaceOffsets
{
    static constexpr char type = 'U';

    static constexpr std::size_t original_order_ref = 11;
    static constexpr std::size_t new_order_ref      = 19;
    static constexpr std::size_t shares             = 27;
    static constexpr std::size_t price              = 31;

    static constexpr std::size_t length = 35;
};

struct OrderReplaceFields
{
    std::uint64_t original_order_ref;
    std::uint64_t new_order_ref;
    std::uint32_t shares;
    std::uint32_t price;
};

// (R) Stock Directory

struct StockDirectoryOffsets
{
    static constexpr char type = 'R';

    static constexpr std::size_t stock          = 11;
    static constexpr std::size_t round_lot_size = 21;

    static constexpr std::size_t length = 39;
};

struct StockDirectoryFields
{
    std::array<char, 8> stock;
    std::uint32_t       round_lot_size;
};

// (S) System Event

enum class SystemEventCode : char
{
    StartOfMessages    = 'O',
    StartOfSystemHours = 'S',
    StartOfMarketHours = 'Q',
    EndOfMarketHours   = 'M',
    EndOfSystemHours   = 'E',
    EndOfMessages      = 'C',
};

struct SystemEventOffsets
{
    static constexpr char type = 'S';

    static constexpr std::size_t event_code = 11;

    static constexpr std::size_t length = 12;
};

struct SystemEventFields
{
    SystemEventCode event_code;
};

// (H) Stock Trading Action

enum class TradingState : char
{
    Halted        = 'H',
    Paused        = 'P',
    QuotationOnly = 'Q',
    Trading       = 'T',
};

struct StockTradingActionOffsets
{
    static constexpr char type = 'H';

    static constexpr std::size_t stock         = 11;
    static constexpr std::size_t trading_state = 19;

    static constexpr std::size_t length = 25;
};


struct StockTradingActionFields
{
    std::array<char, 8> stock;
    TradingState        trading_state;
};

// TODO(#53): take a template Handler instead of Market&, so one decoder can drive the book, a
// recorder or a test checker, and the decoder no longer depends on book/:
//
//   template <class Handler>
//   bool process_packet(std::span<const std::byte> packet, Handler& handler) noexcept;
//
//   case AddOrderOffsets::type:   handler.on_add(header.stock_locate, decode_add_order(data));
//
//   struct BookHandler
//   {
//       book::Market& market;
//       void on_add(std::uint16_t locate, const AddOrderFields& f) noexcept;   // market.book -> add
//       // on_reduce, on_remove, on_replace, ...
//   };

// packet = ENTIRE payload, message = ONE ITCH message (header + messages).
[[nodiscard]] bool process_packet(std::span<const std::byte> packet, book::Market& market) noexcept;

namespace detail
{
[[nodiscard]] bool process_message(std::span<const std::byte> message, book::Market& market) noexcept;

MoldHeaderFields             decode_mold_header(const std::byte* packet) noexcept;
MessageHeaderFields          decode_message_header(const std::byte* message) noexcept;
AddOrderFields               decode_add_order(const std::byte* message) noexcept;
OrderExecutedFields          decode_order_executed(const std::byte* message) noexcept;
OrderExecutedWithPriceFields decode_order_executed_with_price(const std::byte* message) noexcept;
OrderCancelFields            decode_order_cancel(const std::byte* message) noexcept;
OrderDeleteFields            decode_order_delete(const std::byte* message) noexcept;
OrderReplaceFields           decode_order_replace(const std::byte* message) noexcept;
StockDirectoryFields         decode_stock_directory(const std::byte* message) noexcept;
SystemEventFields            decode_system_event(const std::byte* message) noexcept;
StockTradingActionFields     decode_stock_trading_action(const std::byte* message) noexcept;
} // namespace detail
} // namespace mm::itch
