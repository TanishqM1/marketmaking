/*
 * itch_test: hand-built MoldUDP64 packets and ITCH messages.
 *
 * Builders write big-endian bytes exactly as they appear on the wire, so each
 * test reads like the spec: header fields, then body fields in order.
 *
 *   message('A', locate, ts) + be64(ref) + 'B' + be32(shares) + stock + be32(price)
 *        |
 *   mold_packet(seq, {msg, msg, ...})  ->  parse()  ->  true / false
 *        |
 *   decode_*(msg.data())  ->  Fields  ->  compare with what was written
 *
 *   parse(packet): framing + decoding only, against a Market that trades nothing (every order
 *   message is skipped). PacketToBook: a Market trading locate 7, checked through its Book.
 */
#include "itch/itch.hpp"

#include "book/market.hpp"
#include "memory/memory.hpp"
#include "platform/platform.hpp"

#include <gtest/gtest.h>

#include <array>
#include <span>
#include <string_view>
#include <vector>

using namespace mm::itch;

namespace
{
using Bytes = std::vector<std::byte>;

alignas(mm::kCacheLine) std::byte g_memory[1 << 20];

constexpr std::uint16_t LOCATE = 7;
constexpr std::uint32_t PRICE  = 1'000'000;

constexpr std::array<mm::book::StockConfig, 1> TRADED{
    {{.locate = LOCATE, .close_price = PRICE, .tick = 100, .levels = 1024, .max_orders = 1024}}};

struct TestMarket
{
    mm::memory::HugepageAllocator allocator{g_memory};
    mm::book::Market              market;

    explicit TestMarket(std::span<const mm::book::StockConfig> stocks)
        : market{allocator, stocks}
    {
    }

    mm::book::Book& book() { return *market.book(LOCATE); }
};

bool parse(std::span<const std::byte> packet)
{
    TestMarket nothing_traded{std::span<const mm::book::StockConfig>{}};
    return process_packet(packet, nothing_traded.market);
}

void put_be(Bytes& out, std::uint64_t value, std::size_t width)
{
    for (std::size_t i = 0; i < width; ++i)
    {
        out.push_back(static_cast<std::byte>(value >> (8 * (width - 1 - i))));
    }
}

void put_char(Bytes& out, char c)
{
    out.push_back(static_cast<std::byte>(c));
}

void put_text(Bytes& out, std::string_view text, std::size_t width)
{
    for (std::size_t i = 0; i < width; ++i)
    {
        put_char(out, i < text.size() ? text[i] : ' ');
    }
}

Bytes message(char type, std::uint16_t locate, std::uint64_t timestamp)
{
    Bytes out;
    put_char(out, type);
    put_be(out, locate, 2);
    put_be(out, 0, 2);
    put_be(out, timestamp, 6);
    return out;
}

Bytes add_order(std::uint64_t ref, char side, std::uint32_t shares, std::uint32_t price)
{
    Bytes out = message('A', 7, 34'200'000'000'000);
    put_be(out, ref, 8);
    put_char(out, side);
    put_be(out, shares, 4);
    put_text(out, "AAPL", 8);
    put_be(out, price, 4);
    return out;
}

Bytes order_delete(std::uint64_t ref)
{
    Bytes out = message('D', 7, 1);
    put_be(out, ref, 8);
    return out;
}

Bytes add_order_with_mpid(std::uint64_t ref, char side, std::uint32_t shares, std::uint32_t price)
{
    Bytes out = add_order(ref, side, shares, price);
    out[0]    = static_cast<std::byte>('F');
    put_text(out, "GSCO", 4);
    return out;
}

Bytes order_executed(std::uint64_t ref, std::uint32_t shares)
{
    Bytes out = message('E', 7, 1);
    put_be(out, ref, 8);
    put_be(out, shares, 4);
    put_be(out, 555, 8);
    return out;
}

Bytes order_executed_with_price(std::uint64_t ref, std::uint32_t shares, std::uint32_t price)
{
    Bytes out = message('C', 7, 1);
    put_be(out, ref, 8);
    put_be(out, shares, 4);
    put_be(out, 556, 8);
    put_char(out, 'Y');
    put_be(out, price, 4);
    return out;
}

Bytes order_cancel(std::uint64_t ref, std::uint32_t shares)
{
    Bytes out = message('X', 7, 1);
    put_be(out, ref, 8);
    put_be(out, shares, 4);
    return out;
}

Bytes order_replace(std::uint64_t old_ref, std::uint64_t new_ref, std::uint32_t shares, std::uint32_t price)
{
    Bytes out = message('U', 7, 1);
    put_be(out, old_ref, 8);
    put_be(out, new_ref, 8);
    put_be(out, shares, 4);
    put_be(out, price, 4);
    return out;
}

Bytes at_locate(Bytes m, std::uint16_t locate)
{
    m[1] = static_cast<std::byte>(locate >> 8);
    m[2] = static_cast<std::byte>(locate & 0xFF);
    return m;
}

Bytes mold_packet(std::uint64_t seq, const std::vector<Bytes>& messages)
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
} // namespace

TEST(ReadBigEndian, AllWidths)
{
    Bytes b;
    put_be(b, 0x0102030405060708, 8);
    EXPECT_EQ(read_be16(b.data(), 0), 0x0102);
    EXPECT_EQ(read_be32(b.data(), 0), 0x01020304u);
    EXPECT_EQ(read_be48(b.data(), 0), 0x010203040506u);
    EXPECT_EQ(read_be64(b.data(), 0), 0x0102030405060708u);
    EXPECT_EQ(read_be48(b.data(), 2), 0x030405060708u);
}

TEST(Decode, MoldHeader)
{
    Bytes p = mold_packet(123456789, {order_delete(1), order_delete(2)});
    MoldHeaderFields h = detail::decode_mold_header(p.data());
    EXPECT_EQ(h.sequence_number, 123456789u);
    EXPECT_EQ(h.message_count, 2);
}

TEST(Decode, MessageHeader)
{
    Bytes m = add_order(1, 'B', 100, 1'234'500);
    MessageHeaderFields h = detail::decode_message_header(m.data());
    EXPECT_EQ(h.type, 'A');
    EXPECT_EQ(h.stock_locate, 7);
    EXPECT_EQ(h.timestamp, 34'200'000'000'000u);
}

TEST(Decode, AddOrder)
{
    Bytes m = add_order(0xDEADBEEF01, 'S', 300, 1'234'500);
    ASSERT_EQ(m.size(), AddOrderOffsets::length);
    AddOrderFields f = detail::decode_add_order(m.data());
    EXPECT_EQ(f.order_ref, 0xDEADBEEF01u);
    EXPECT_EQ(f.side, Side::Sell);
    EXPECT_EQ(f.shares, 300u);
    EXPECT_EQ(f.price, 1'234'500u);
}

TEST(Decode, AddOrderWithMpid)
{
    Bytes m = add_order(42, 'B', 10, 500);
    m[0] = static_cast<std::byte>('F');
    put_text(m, "GSCO", 4);
    ASSERT_EQ(m.size(), AddOrderWithMpidOffsets::length);
    AddOrderWithMpidFields f = detail::decode_add_order(m.data());
    EXPECT_EQ(f.order_ref, 42u);
    EXPECT_EQ(f.side, Side::Buy);
    EXPECT_EQ(f.price, 500u);
    EXPECT_TRUE(parse(mold_packet(1, {m})));
}

TEST(Decode, OrderExecuted)
{
    Bytes m = message('E', 7, 1);
    put_be(m, 99, 8);
    put_be(m, 25, 4);
    put_be(m, 555, 8);
    ASSERT_EQ(m.size(), OrderExecutedOffsets::length);
    OrderExecutedFields f = detail::decode_order_executed(m.data());
    EXPECT_EQ(f.order_ref, 99u);
    EXPECT_EQ(f.executed_shares, 25u);
    EXPECT_TRUE(parse(mold_packet(1, {m})));
}

TEST(Decode, OrderExecutedWithPrice)
{
    Bytes m = message('C', 7, 1);
    put_be(m, 99, 8);
    put_be(m, 25, 4);
    put_be(m, 555, 8);
    put_char(m, 'Y');
    put_be(m, 1'000'100, 4);
    ASSERT_EQ(m.size(), OrderExecutedWithPriceOffsets::length);
    OrderExecutedWithPriceFields f = detail::decode_order_executed_with_price(m.data());
    EXPECT_EQ(f.order_ref, 99u);
    EXPECT_EQ(f.executed_shares, 25u);
    EXPECT_EQ(f.execution_price, 1'000'100u);
    EXPECT_TRUE(f.printable);
    EXPECT_TRUE(parse(mold_packet(1, {m})));
}

TEST(Decode, OrderCancel)
{
    Bytes m = message('X', 7, 1);
    put_be(m, 77, 8);
    put_be(m, 40, 4);
    ASSERT_EQ(m.size(), OrderCancelOffsets::length);
    OrderCancelFields f = detail::decode_order_cancel(m.data());
    EXPECT_EQ(f.order_ref, 77u);
    EXPECT_EQ(f.cancelled_shares, 40u);
    EXPECT_TRUE(parse(mold_packet(1, {m})));
}

TEST(Decode, OrderDelete)
{
    Bytes m = order_delete(0x0102030405060708);
    ASSERT_EQ(m.size(), OrderDeleteOffsets::length);
    EXPECT_EQ(detail::decode_order_delete(m.data()).order_ref, 0x0102030405060708u);
    EXPECT_TRUE(parse(mold_packet(1, {m})));
}

TEST(Decode, OrderReplace)
{
    Bytes m = message('U', 7, 1);
    put_be(m, 10, 8);
    put_be(m, 11, 8);
    put_be(m, 200, 4);
    put_be(m, 999'900, 4);
    ASSERT_EQ(m.size(), OrderReplaceOffsets::length);
    OrderReplaceFields f = detail::decode_order_replace(m.data());
    EXPECT_EQ(f.original_order_ref, 10u);
    EXPECT_EQ(f.new_order_ref, 11u);
    EXPECT_EQ(f.shares, 200u);
    EXPECT_EQ(f.price, 999'900u);
    EXPECT_TRUE(parse(mold_packet(1, {m})));
}

TEST(Decode, StockDirectory)
{
    Bytes m = message('R', 7, 1);
    put_text(m, "AAPL", 8);
    put_char(m, 'Q');
    put_char(m, 'N');
    put_be(m, 100, 4);
    put_text(m, "", StockDirectoryOffsets::length - m.size());
    ASSERT_EQ(m.size(), StockDirectoryOffsets::length);
    StockDirectoryFields f = detail::decode_stock_directory(m.data());
    EXPECT_EQ(std::string_view(f.stock.data(), f.stock.size()), "AAPL    ");
    EXPECT_EQ(f.round_lot_size, 100u);
    EXPECT_TRUE(parse(mold_packet(1, {m})));
}

TEST(Decode, SystemEvent)
{
    Bytes m = message('S', 0, 1);
    put_char(m, 'Q');
    ASSERT_EQ(m.size(), SystemEventOffsets::length);
    EXPECT_EQ(detail::decode_system_event(m.data()).event_code,
              SystemEventCode::StartOfMarketHours);
    EXPECT_TRUE(parse(mold_packet(1, {m})));
}

TEST(Decode, StockTradingAction)
{
    Bytes m = message('H', 7, 1);
    put_text(m, "AAPL", 8);
    put_char(m, 'H');
    put_char(m, ' ');
    put_text(m, "T1", 4);
    ASSERT_EQ(m.size(), StockTradingActionOffsets::length);
    StockTradingActionFields f = detail::decode_stock_trading_action(m.data());
    EXPECT_EQ(std::string_view(f.stock.data(), f.stock.size()), "AAPL    ");
    EXPECT_EQ(f.trading_state, TradingState::Halted);
    EXPECT_TRUE(parse(mold_packet(1, {m})));
}

TEST(ProcessPacket, SingleAddOrder)
{
    EXPECT_TRUE(parse(mold_packet(1, {add_order(1, 'B', 100, 10'000)})));
}

TEST(ProcessPacket, TwoMessages)
{
    EXPECT_TRUE(parse(mold_packet(1, {add_order(1, 'B', 100, 10'000), order_delete(1)})));
}

TEST(ProcessPacket, SecondMessageIsReached)
{
    Bytes bad = add_order(2, 'B', 100, 10'000);
    bad.resize(30);
    EXPECT_FALSE(parse(mold_packet(1, {add_order(1, 'B', 100, 10'000), bad})));
}

TEST(ProcessPacket, Heartbeat)
{
    EXPECT_TRUE(parse(mold_packet(5, {})));
}

TEST(ProcessPacket, EndOfSession)
{
    Bytes p = mold_packet(5, {});
    p[MoldHeaderOffsets::message_count]     = std::byte{0xFF};
    p[MoldHeaderOffsets::message_count + 1] = std::byte{0xFF};
    EXPECT_TRUE(parse(p));
    p.push_back(std::byte{0});
    EXPECT_FALSE(parse(p));
}

TEST(ProcessPacket, ShorterThanMoldHeader)
{
    Bytes p(MoldHeaderOffsets::size - 1);
    EXPECT_FALSE(parse(p));
}

TEST(ProcessPacket, CountLargerThanMessages)
{
    Bytes p = mold_packet(1, {order_delete(1)});
    p[MoldHeaderOffsets::message_count + 1] = std::byte{2};
    EXPECT_FALSE(parse(p));
}

TEST(ProcessPacket, LengthPrefixPastEnd)
{
    Bytes p = mold_packet(1, {order_delete(1)});
    p.pop_back();
    EXPECT_FALSE(parse(p));
}

TEST(ProcessPacket, ZeroLengthMessage)
{
    Bytes p = mold_packet(1, {Bytes{}});
    EXPECT_FALSE(parse(p));
}

TEST(ProcessPacket, KnownTypeWrongLength)
{
    Bytes m = add_order(1, 'B', 100, 10'000);
    m.resize(30);
    EXPECT_FALSE(parse(mold_packet(1, {m})));
}

TEST(ProcessPacket, UnknownTypeSkipped)
{
    Bytes unknown = message('Z', 7, 1);
    put_be(unknown, 0, 5);
    EXPECT_TRUE(parse(mold_packet(1, {unknown, order_delete(1)})));
}

TEST(ProcessPacket, TrailingBytes)
{
    Bytes p = mold_packet(1, {order_delete(1)});
    p.push_back(std::byte{0});
    EXPECT_FALSE(parse(p));
}

TEST(PacketToBook, AddAndAddWithMpidBuildBothSides)
{
    TestMarket       traded{TRADED};
    mm::book::Book& book = traded.book();

    Bytes p = mold_packet(1, {add_order(1, 'B', 100, PRICE), add_order_with_mpid(2, 'S', 50, PRICE + 100)});
    ASSERT_TRUE(process_packet(p, traded.market));

    EXPECT_EQ(book.best_bid().price, PRICE);
    EXPECT_EQ(book.best_bid().qty, 100u);
    EXPECT_EQ(book.best_ask().price, PRICE + 100);
    EXPECT_EQ(book.best_ask().qty, 50u);
    EXPECT_EQ((*book.order(1)).side, mm::book::Side::Buy);
    EXPECT_EQ((*book.order(2)).side, mm::book::Side::Sell);
}

TEST(PacketToBook, ExecuteExecuteWithPriceCancelThenDelete)
{
    TestMarket       traded{TRADED};
    mm::book::Book& book = traded.book();

    ASSERT_TRUE(process_packet(mold_packet(1, {add_order(1, 'B', 100, PRICE)}), traded.market));
    ASSERT_TRUE(process_packet(
        mold_packet(2, {order_executed(1, 30), order_executed_with_price(1, 20, PRICE - 500), order_cancel(1, 10)}),
        traded.market));

    EXPECT_EQ((*book.order(1)).remaining, 40u);
    EXPECT_EQ((*book.order(1)).price, PRICE);
    EXPECT_EQ(book.best_bid().price, PRICE);
    EXPECT_EQ(book.best_bid().qty, 40u);

    ASSERT_TRUE(process_packet(mold_packet(3, {order_delete(1)}), traded.market));
    EXPECT_EQ(book.order(1), nullptr);
    EXPECT_EQ(book.best_bid().count, 0u);
}

TEST(PacketToBook, FullExecutionRemovesTheOrder)
{
    TestMarket       traded{TRADED};
    mm::book::Book& book = traded.book();

    ASSERT_TRUE(process_packet(mold_packet(1, {add_order(1, 'S', 100, PRICE), order_executed(1, 100)}), traded.market));
    EXPECT_EQ(book.order(1), nullptr);
    EXPECT_EQ(book.best_ask().count, 0u);
    EXPECT_EQ(book.order_count(), 0u);
}

TEST(PacketToBook, ReplaceGivesNewRefAtTheBackOfTheLine)
{
    TestMarket       traded{TRADED};
    mm::book::Book& book = traded.book();

    Bytes p = mold_packet(
        1, {add_order(1, 'B', 100, PRICE), add_order(2, 'B', 50, PRICE), order_replace(1, 3, 200, PRICE)});
    ASSERT_TRUE(process_packet(p, traded.market));

    EXPECT_EQ(book.order(1), nullptr);
    EXPECT_EQ((*book.order(3)).remaining, 200u);
    EXPECT_EQ((*book.order(3)).side, mm::book::Side::Buy);
    EXPECT_EQ(book.best_bid().qty, 250u);
    EXPECT_EQ(book.best_bid().count, 2u);

    const mm::book::Level& level = book.level(mm::book::Side::Buy, TRADED[0].levels / 2);
    EXPECT_EQ(&book.record(level.head), book.order(2));
    EXPECT_EQ(&book.record(level.tail), book.order(3));
}

TEST(PacketToBook, BadSideByteRejectsThePacket)
{
    TestMarket       traded{TRADED};
    mm::book::Book& book = traded.book();

    EXPECT_FALSE(process_packet(mold_packet(1, {add_order(1, 'X', 100, PRICE)}), traded.market));
    EXPECT_FALSE(process_packet(mold_packet(2, {add_order_with_mpid(2, 'b', 100, PRICE)}), traded.market));
    EXPECT_EQ(book.order_count(), 0u);
    EXPECT_EQ(book.best_bid().count, 0u);
    EXPECT_EQ(book.best_ask().count, 0u);
}

TEST(PacketToBook, UntradedLocateIsSkipped)
{
    TestMarket       traded{TRADED};
    mm::book::Book& book = traded.book();

    Bytes p = mold_packet(1, {at_locate(add_order(1, 'B', 100, PRICE), 8), at_locate(order_delete(99), 8)});
    EXPECT_TRUE(process_packet(p, traded.market));
    EXPECT_EQ(traded.market.book(8), nullptr);
    EXPECT_EQ(book.order_count(), 0u);
    EXPECT_EQ(book.best_bid().count, 0u);
}
