/*
 * itch: process_packet / process_message and the per-type decoders.
 *
 * process_packet walks the MoldUDP64 framing. Every length is checked against
 * the bytes actually left before anything is read, so a short or corrupt packet
 * returns false instead of reading past the buffer.
 *
 *   packet < 20 bytes ............................. false
 *   decode Mold header (seq, count)
 *   count == 0xFFFF (end of session) .............. true if nothing follows
 *   repeat count times:
 *       < 2 bytes left for the length ............. false
 *       message_length == 0 or > bytes left ....... false
 *       process_message(next `message_length` bytes, market), in this order:
 *           1. type -> expected_length(type)
 *                a type we don't decode ........... skipped
 *                wrong length ..................... false
 *           2. R / S / H .......................... decode -> TODO (locates #46, session + halts #55)
 *           3. locate -> market.book(locate)        only the 2-byte locate is read
 *                not traded ....................... skipped (body not decoded)
 *           4. A/F/E/C/X/D/U ...................... decode -> add / reduce / remove / replace
 *                A/F, side byte not 'B' or 'S' .... false
 *   bytes left over after count messages ......... false
 *
 * The minimal book trusts every message: a ref it doesn't know (we joined mid-day, a gap, a
 * stray packet) is a null dereference. TODO(#50): check, count and skip instead.
 *
 * The decoders assume the length was already checked; only process_message and
 * tests call them.
 */
#include "itch/itch.hpp"

#include <optional>

namespace mm::itch
{
namespace
{
[[nodiscard]] std::optional<book::Side> to_book_side(Side side) noexcept
{
    if (side == Side::Buy)
    {
        return book::Side::Buy;
    }
    if (side == Side::Sell)
    {
        return book::Side::Sell;
    }
    return std::nullopt;
}

[[nodiscard]] std::size_t expected_length(char type) noexcept
{
    switch (type)
    {
        case AddOrderOffsets::type:               return AddOrderOffsets::length;
        case AddOrderWithMpidOffsets::type:       return AddOrderWithMpidOffsets::length;
        case OrderExecutedOffsets::type:          return OrderExecutedOffsets::length;
        case OrderExecutedWithPriceOffsets::type: return OrderExecutedWithPriceOffsets::length;
        case OrderCancelOffsets::type:            return OrderCancelOffsets::length;
        case OrderDeleteOffsets::type:            return OrderDeleteOffsets::length;
        case OrderReplaceOffsets::type:           return OrderReplaceOffsets::length;
        case StockDirectoryOffsets::type:         return StockDirectoryOffsets::length;
        case SystemEventOffsets::type:            return SystemEventOffsets::length;
        case StockTradingActionOffsets::type:     return StockTradingActionOffsets::length;
        default:                                  return 0;
    }
}
} // namespace

bool process_packet(std::span<const std::byte> packet, book::Market& market) noexcept
{
    // packet too small (cannot contain a valid header, which is 20 bytes)
    if (packet.size() < MoldHeaderOffsets::size) [[unlikely]]
    {
        return false;
    }

    // decode header
    MoldHeaderFields header = detail::decode_mold_header(packet.data());

    // end of session
    if (header.message_count == MOLD_END_OF_SESSION) [[unlikely]]
    {
        // TODO(#55): end of session.
        if (packet.size() != MoldHeaderOffsets::size)
        {
            return false;
        }
        return true;
    }

    std::size_t offset = MoldHeaderOffsets::size;
    // MOLD header gives us a message count.
    for (std::uint16_t i = 0; i < header.message_count; ++i)
    {
        // if there are not "2" bytes left (minimum for a length)
        if (packet.size() - offset < MOLD_LENGTH_PREFIX) [[unlikely]]
        {
            return false;
        }
        // read length, updated offset by length size.
        std::uint16_t message_length = read_be16(packet.data(), offset);
        offset += MOLD_LENGTH_PREFIX;

        // length OOB (0 < length <= bytes left in packet)
        if (message_length == 0 || message_length > packet.size() - offset) [[unlikely]]
        {
            return false;
        }

        // return if process_message returns false (default error return type).
        if (!detail::process_message(packet.subspan(offset, message_length), market)) [[unlikely]]
        {
            return false;
        }
        // update offset by length of the message we just read
        offset += message_length;
    }

    // error if we did not make it to end of packet for some reason.
    // this would happen if the packet has extra bytes the MOLD header did not count.
    if (offset != packet.size()) [[unlikely]]
    {
        return false;
    }
    return true;
}

namespace detail
{
bool process_message(std::span<const std::byte> message, book::Market& market) noexcept
{
    // pointer to start of message we are reading.
    const std::byte* data = message.data();
    char             type = static_cast<char>(data[MessageHeaderOffsets::type]);

    std::size_t length = expected_length(type);
    if (length == 0)
    {
        return true;
    }
    if (message.size() != length) [[unlikely]]
    {
        return false;
    }

    switch (type)
    {
        case StockDirectoryOffsets::type:
        {
            [[maybe_unused]] MessageHeaderFields  header = decode_message_header(data);
            [[maybe_unused]] StockDirectoryFields fields = decode_stock_directory(data);
            // TODO(#46): map header.stock_locate -> fields.stock at startup.
            return true;
        }
        case SystemEventOffsets::type:
        {
            [[maybe_unused]] SystemEventFields fields = decode_system_event(data);
            // TODO(#55): session state (start/end of market hours).
            return true;
        }
        case StockTradingActionOffsets::type:
        {
            [[maybe_unused]] MessageHeaderFields      header = decode_message_header(data);
            [[maybe_unused]] StockTradingActionFields fields = decode_stock_trading_action(data);
            // TODO(#55): per-symbol halt state (header.stock_locate, fields).
            return true;
        }
        default:
            break;
    }

    book::Book* book = market.book(read_be16(data, MessageHeaderOffsets::stock_locate));
    if (book == nullptr)
    {
        return true;
    }

    // switch statement based on the type, which we can read at the "data" byte.
    switch (type)
    {
        case AddOrderOffsets::type:
        case AddOrderWithMpidOffsets::type:
        {
            AddOrderFields            fields = decode_add_order(data);
            std::optional<book::Side> side   = to_book_side(fields.side);
            if (!side.has_value()) [[unlikely]]
            {
                return false;
            }
            (*book).add({.ref = fields.order_ref, .shares = fields.shares, .price = fields.price, .side = *side});
            return true;
        }
        case OrderExecutedOffsets::type:
        {
            OrderExecutedFields fields = decode_order_executed(data);
            (*book).reduce(fields.order_ref, fields.executed_shares);
            return true;
        }
        case OrderExecutedWithPriceOffsets::type:
        {
            OrderExecutedWithPriceFields fields = decode_order_executed_with_price(data);
            (*book).reduce(fields.order_ref, fields.executed_shares);
            return true;
        }
        case OrderCancelOffsets::type:
        {
            OrderCancelFields fields = decode_order_cancel(data);
            (*book).reduce(fields.order_ref, fields.cancelled_shares);
            return true;
        }
        case OrderDeleteOffsets::type:
        {
            OrderDeleteFields fields = decode_order_delete(data);
            (*book).remove(fields.order_ref);
            return true;
        }
        case OrderReplaceOffsets::type:
        {
            OrderReplaceFields fields = decode_order_replace(data);
            (*book).replace({.old_ref = fields.original_order_ref,
                             .new_ref = fields.new_order_ref,
                             .shares  = fields.shares,
                             .price   = fields.price});
            return true;
        }
        default:
            return true;
    }
}

MoldHeaderFields decode_mold_header(const std::byte* packet) noexcept
{
    return MoldHeaderFields{
        .sequence_number = read_be64(packet, MoldHeaderOffsets::sequence_number),
        .message_count   = read_be16(packet, MoldHeaderOffsets::message_count),
    };
}

MessageHeaderFields decode_message_header(const std::byte* message) noexcept
{
    return MessageHeaderFields{
        .timestamp    = read_be48(message, MessageHeaderOffsets::timestamp),
        .stock_locate = read_be16(message, MessageHeaderOffsets::stock_locate),
        .type         = static_cast<char>(message[MessageHeaderOffsets::type]),
    };
}

AddOrderFields decode_add_order(const std::byte* message) noexcept
{
    return AddOrderFields{
        .order_ref = read_be64(message, AddOrderOffsets::order_ref),
        .shares    = read_be32(message, AddOrderOffsets::shares),
        .price     = read_be32(message, AddOrderOffsets::price),
        .side      = static_cast<Side>(message[AddOrderOffsets::side]),
    };
}

OrderExecutedFields decode_order_executed(const std::byte* message) noexcept
{
    return OrderExecutedFields{
        .order_ref       = read_be64(message, OrderExecutedOffsets::order_ref),
        .executed_shares = read_be32(message, OrderExecutedOffsets::executed_shares),
    };
}

OrderExecutedWithPriceFields decode_order_executed_with_price(const std::byte* message) noexcept
{
    return OrderExecutedWithPriceFields{
        .order_ref       = read_be64(message, OrderExecutedWithPriceOffsets::order_ref),
        .executed_shares = read_be32(message, OrderExecutedWithPriceOffsets::executed_shares),
        .execution_price = read_be32(message, OrderExecutedWithPriceOffsets::execution_price),
        .printable =
            static_cast<char>(message[OrderExecutedWithPriceOffsets::printable]) == 'Y',
    };
}

OrderCancelFields decode_order_cancel(const std::byte* message) noexcept
{
    return OrderCancelFields{
        .order_ref        = read_be64(message, OrderCancelOffsets::order_ref),
        .cancelled_shares = read_be32(message, OrderCancelOffsets::cancelled_shares),
    };
}

OrderDeleteFields decode_order_delete(const std::byte* message) noexcept
{
    return OrderDeleteFields{
        .order_ref = read_be64(message, OrderDeleteOffsets::order_ref),
    };
}

OrderReplaceFields decode_order_replace(const std::byte* message) noexcept
{
    return OrderReplaceFields{
        .original_order_ref = read_be64(message, OrderReplaceOffsets::original_order_ref),
        .new_order_ref      = read_be64(message, OrderReplaceOffsets::new_order_ref),
        .shares             = read_be32(message, OrderReplaceOffsets::shares),
        .price              = read_be32(message, OrderReplaceOffsets::price),
    };
}

StockDirectoryFields decode_stock_directory(const std::byte* message) noexcept
{
    StockDirectoryFields fields{};
    std::memcpy(fields.stock.data(), &message[StockDirectoryOffsets::stock], fields.stock.size());
    fields.round_lot_size = read_be32(message, StockDirectoryOffsets::round_lot_size);
    return fields;
}

SystemEventFields decode_system_event(const std::byte* message) noexcept
{
    return SystemEventFields{
        .event_code = static_cast<SystemEventCode>(message[SystemEventOffsets::event_code]),
    };
}

StockTradingActionFields decode_stock_trading_action(const std::byte* message) noexcept
{
    StockTradingActionFields fields{};
    std::memcpy(fields.stock.data(), &message[StockTradingActionOffsets::stock],
                fields.stock.size());
    fields.trading_state =
        static_cast<TradingState>(message[StockTradingActionOffsets::trading_state]);
    return fields;
}
} // namespace detail
} // namespace mm::itch
