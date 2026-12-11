/*
 * market_test: Market over a plain cache-aligned array (no hugepage).
 *
 *   traded locate     ->  its own Book, with the configured window
 *   untraded locate   ->  nullptr
 *   orders            ->  each book has its own order map + pool: the same ref can live in two books
 *   books are separate->  an order in one stock's levels isn't in another's
 *   books + their memory  ->  live inside the allocator's region (the hugepage in mm)
 *   duplicate locate / bad levels / bad max_orders  ->  invalid_argument;  out of room  ->  length_error
 */
#include "book/market.hpp"
#include "platform/platform.hpp"

#include <gtest/gtest.h>

#include <array>
#include <stdexcept>

using namespace mm;
using namespace mm::book;

namespace
{
alignas(kCacheLine) std::byte g_memory[1 << 20];

constexpr std::array<StockConfig, 3> STOCKS{{
    {.locate = 7, .close_price = 1'000'000, .tick = 100, .levels = 1024, .max_orders = 1024, .overflow_levels = 64},
    {.locate = 9, .close_price = 500'000, .tick = 100, .levels = 512, .max_orders = 512, .overflow_levels = 64},
    {.locate = 12, .close_price = 2'000'000, .tick = 50, .levels = 2048, .max_orders = 2048, .overflow_levels = 64},
}};

bool inside(const void* at)
{
    const std::byte* p = reinterpret_cast<const std::byte*>(at);
    return p >= g_memory && p < g_memory + sizeof(g_memory);
}
} // namespace

TEST(Market, TradedLocatesGetTheirBook)
{
    memory::HugepageAllocator allocator{g_memory};
    Market                    market{allocator, STOCKS};

    for (const StockConfig& stock : STOCKS)
    {
        Book* book = market.book(stock.locate);
        ASSERT_NE(book, nullptr);
        EXPECT_EQ((*book).levels(), stock.levels);
        EXPECT_EQ((*book).tick(), stock.tick);
        EXPECT_EQ((*book).price_of(stock.levels / 2), stock.close_price);
        EXPECT_EQ((*book).best_level(Side::Buy), NO_LEVEL);
        EXPECT_EQ((*book).best_level(Side::Sell), NO_LEVEL);
    }
}

TEST(Market, UntradedLocatesAreNull)
{
    memory::HugepageAllocator allocator{g_memory};
    Market                    market{allocator, STOCKS};

    EXPECT_EQ(market.book(0), nullptr);
    EXPECT_EQ(market.book(8), nullptr);
    EXPECT_EQ(market.book(65535), nullptr);
}

TEST(Market, EachBookHasItsOwnOrders)
{
    memory::HugepageAllocator allocator{g_memory};
    Market                    market{allocator, STOCKS};

    for (const Book& book : market.books())
    {
        EXPECT_EQ(book.order_count(), 0u);
    }
    (*market.book(7)).add({.ref = 42, .shares = 100, .price = 1'000'000, .side = Side::Buy});
    ASSERT_NE((*market.book(7)).order(42), nullptr);
    EXPECT_EQ((*(*market.book(7)).order(42)).remaining, 100u);
    EXPECT_EQ((*market.book(9)).order(42), nullptr);

    (*market.book(9)).add({.ref = 42, .shares = 300, .price = 500'000, .side = Side::Sell});
    EXPECT_EQ((*(*market.book(9)).order(42)).remaining, 300u);
    EXPECT_EQ((*market.book(7)).counters().duplicate_ref, 0u);
    EXPECT_EQ((*market.book(9)).counters().duplicate_ref, 0u);
}

TEST(Market, BooksAreSeparate)
{
    memory::HugepageAllocator allocator{g_memory};
    Market                    market{allocator, STOCKS};

    (*market.book(7)).add({.ref = 1, .shares = 100, .price = 1'000'000, .side = Side::Buy});
    EXPECT_EQ((*market.book(7)).best_bid().qty, 100u);
    EXPECT_EQ((*market.book(9)).best_bid().count, 0u);
    EXPECT_EQ((*market.book(12)).best_bid().count, 0u);
}

TEST(Market, EverythingLivesInTheRegion)
{
    memory::HugepageAllocator allocator{g_memory};
    Market                    market{allocator, STOCKS};

    ASSERT_EQ(market.books().size(), STOCKS.size());
    for (const Book& book : market.books())
    {
        EXPECT_TRUE(inside(&book));
        EXPECT_TRUE(inside(&book.level(Side::Buy, 0)));
        EXPECT_TRUE(inside(&book.level(Side::Sell, book.levels() - 1)));
    }
    for (std::size_t i = 0; i < STOCKS.size(); ++i)
    {
        const Book& book = market.books()[i];
        (*market.book(STOCKS[i].locate)).add({.ref = 1, .shares = 10, .price = 1, .side = Side::Buy});
        EXPECT_TRUE(inside(&book.entry(book.slot_of(1))));
        EXPECT_TRUE(inside(book.overflow(Side::Buy).data()));
    }
    EXPECT_EQ(market.book(9), &market.books()[1]);
}

TEST(Market, DuplicateLocateThrows)
{
    memory::HugepageAllocator            allocator{g_memory};
    constexpr StockConfig                stock{.locate = 7, .close_price = 1'000'000, .tick = 100, .levels = 64, .max_orders = 64, .overflow_levels = 8};
    constexpr std::array<StockConfig, 2> duplicate{{stock, stock}};
    EXPECT_THROW(Market(allocator, duplicate), std::invalid_argument);
}

TEST(Market, BadLevelsThrows)
{
    memory::HugepageAllocator            allocator{g_memory};
    constexpr std::array<StockConfig, 1> bad{
        {{.locate = 7, .close_price = 1'000'000, .tick = 100, .levels = 100, .max_orders = 64, .overflow_levels = 8}}};
    EXPECT_THROW(Market(allocator, bad), std::invalid_argument);
}

TEST(Market, BadMaxOrdersThrows)
{
    memory::HugepageAllocator            allocator{g_memory};
    constexpr std::array<StockConfig, 1> bad{
        {{.locate = 7, .close_price = 1'000'000, .tick = 100, .levels = 64, .max_orders = 0, .overflow_levels = 8}}};
    EXPECT_THROW(Market(allocator, bad), std::invalid_argument);
}

TEST(Market, OutOfRoomThrows)
{
    memory::HugepageAllocator allocator{std::span<std::byte>{g_memory}.first(LOCATES * 2 + 1024)};
    EXPECT_THROW(Market(allocator, STOCKS), std::length_error);
}
