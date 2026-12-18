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
 *       process_message(next `message_length` bytes, market)
 *           known type, wrong length .............. false
 *           A/F/E/C/X/D/U, locate not traded ...... skipped (body not decoded)
 *           A/F, side byte not 'B' or 'S' ......... false
 *           A/F/E/C/X/D/U, traded ................. decode -> add / reduce / remove / replace
 *           R / S / H ............................. decode -> TODO (locates #46, session + halts #55)
 *           anything else ......................... skipped
 *   bytes left over after count messages ......... false
 *
 * The minimal book trusts every message: a ref it doesn't know (we joined mid-day, a gap, a
 * stray packet) is a null dereference. TODO(#50): check, count and skip instead.
 *
 * The decoders assume the length was already checked; only process_message and
 * tests call them.
 */
#include "itch/itch.hpp"

namespace mm::itch
{
namespace
{
[[nodiscard]] bool to_book_side(Side side, book::Side& book_side) noexcept
{
    if (side == Side::Buy)
    {
        book_side = book::Side::Buy;
        return true;
    }
    if (side == Side::Sell)
    {
        book_side = book::Side::Sell;
        return true;
    }
    return false;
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
        // TODO: end of session.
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

    // switch statement based on the type, which we can read at the "data" byte.
    switch (static_cast<char>(data[MessageHeaderOffsets::type]))
    {
        case AddOrderOffsets::type:
        {
            if (message.size() != AddOrderOffsets::length) [[unlikely]]
            {
                return false;
            }
            MessageHeaderFields header = decode_message_header(data);
            book::Book*         book   = market.book(header.stock_locate);
            if (book == nullptr)
            {
                break;
            }
            AddOrderFields fields = decode_add_order(data);
            book::Side     side   = book::Side::Buy;
            if (!to_book_side(fields.side, side)) [[unlikely]]
            {
                return false;
            }
            (*book).add({.ref = fields.order_ref, .shares = fields.shares, .price = fields.price, .side = side});
            break;
        }
        case AddOrderWithMpidOffsets::type:
        {
            if (message.size() != AddOrderWithMpidOffsets::length) [[unlikely]]
            {
                return false;
            }
            MessageHeaderFields header = decode_message_header(data);
            book::Book*         book   = market.book(header.stock_locate);
            if (book == nullptr)
            {
                break;
            }
            AddOrderWithMpidFields fields = decode_add_order(data);
            book::Side             side   = book::Side::Buy;
            if (!to_book_side(fields.side, side)) [[unlikely]]
            {
                return false;
            }
            (*book).add({.ref = fields.order_ref, .shares = fields.shares, .price = fields.price, .side = side});
            break;
        }
        case OrderExecutedOffsets::type:
        {
            if (message.size() != OrderExecutedOffsets::length) [[unlikely]]
            {
                return false;
            }
            MessageHeaderFields header = decode_message_header(data);
            book::Book*         book   = market.book(header.stock_locate);
            if (book == nullptr)
            {
                break;
            }
            OrderExecutedFields fields = decode_order_executed(data);
            (*book).reduce(fields.order_ref, fields.executed_shares);
            break;
        }
        case OrderExecutedWithPriceOffsets::type:
        {
            if (message.size() != OrderExecutedWithPriceOffsets::length) [[unlikely]]
            {
                return false;
            }
            MessageHeaderFields header = decode_message_header(data);
            book::Book*         book   = market.book(header.stock_locate);
            if (book == nullptr)
            {
                break;
            }
            OrderExecutedWithPriceFields fields = decode_order_executed_with_price(data);
            (*book).reduce(fields.order_ref, fields.executed_shares);
            break;
        }
        case OrderCancelOffsets::type:
        {
            if (message.size() != OrderCancelOffsets::length) [[unlikely]]
            {
                return false;
            }
            MessageHeaderFields header = decode_message_header(data);
            book::Book*         book   = market.book(header.stock_locate);
            if (book == nullptr)
            {
                break;
            }
            OrderCancelFields fields = decode_order_cancel(data);
            (*book).reduce(fields.order_ref, fields.cancelled_shares);
            break;
        }
        case OrderDeleteOffsets::type:
        {
            if (message.size() != OrderDeleteOffsets::length) [[unlikely]]
            {
                return false;
            }
            MessageHeaderFields header = decode_message_header(data);
            book::Book*         book   = market.book(header.stock_locate);
            if (book == nullptr)
            {
                break;
            }
            OrderDeleteFields fields = decode_order_delete(data);
            (*book).remove(fields.order_ref);
            break;
        }
        case OrderReplaceOffsets::type:
        {
            if (message.size() != OrderReplaceOffsets::length) [[unlikely]]
            {
                return false;
            }
            MessageHeaderFields header = decode_message_header(data);
            book::Book*         book   = market.book(header.stock_locate);
            if (book == nullptr)
            {
                break;
            }
            OrderReplaceFields fields = decode_order_replace(data);
            (*book).replace({.old_ref = fields.original_order_ref,
                             .new_ref = fields.new_order_ref,
                             .shares  = fields.shares,
                             .price   = fields.price});
            break;
        }
        case StockDirectoryOffsets::type:
        {
            if (message.size() != StockDirectoryOffsets::length) [[unlikely]]
            {
                return false;
            }
            // TODO: remove [[maybe_unused]] once these are used.
            [[maybe_unused]] MessageHeaderFields  header = decode_message_header(data);
            [[maybe_unused]] StockDirectoryFields fields = decode_stock_directory(data);
            // TODO(#46): map header.stock_locate -> fields.stock at startup.
            break;
        }
        case SystemEventOffsets::type:
        {
            if (message.size() != SystemEventOffsets::length) [[unlikely]]
            {
                return false;
            }
            // TODO: remove [[maybe_unused]] once these are used.
            [[maybe_unused]] SystemEventFields fields = decode_system_event(data);
            // TODO(#55): session state (start/end of market hours).
            break;
        }
        case StockTradingActionOffsets::type:
        {
            if (message.size() != StockTradingActionOffsets::length) [[unlikely]]
            {
                return false;
            }
            // TODO: remove [[maybe_unused]] once these are used.
            [[maybe_unused]] MessageHeaderFields      header = decode_message_header(data);
            [[maybe_unused]] StockTradingActionFields fields = decode_stock_trading_action(data);
            // TODO(#55): per-symbol halt state (header.stock_locate, fields).
            break;
        }
        default:
            break;
    }
    return true;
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
