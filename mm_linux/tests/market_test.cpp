/*
 * market_test: Market over a plain cache-aligned array (no hugepage).
 *
 *   traded locate     ->  its own Book, with the configured window
 *   untraded locate   ->  nullptr
 *   orders[ref]       ->  one array shared by every book; an add through one book lands in it
 *   books are separate->  an order in one stock's levels isn't in another's
 *   books + orders    ->  live inside the allocator's region (the hugepage in mm)
 *   duplicate locate / bad levels / bad max_order_ref  ->  invalid_argument;  out of room  ->  length_error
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

constexpr std::size_t ORDERS = 4096;

constexpr std::array<StockConfig, 3> STOCKS{{
    {.locate = 7, .close_price = 1'000'000, .tick = 100, .levels = 1024},
    {.locate = 9, .close_price = 500'000, .tick = 100, .levels = 512},
    {.locate = 12, .close_price = 2'000'000, .tick = 50, .levels = 2048},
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
    Market                    market{allocator, STOCKS, ORDERS};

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
    Market                    market{allocator, STOCKS, ORDERS};

    EXPECT_EQ(market.book(0), nullptr);
    EXPECT_EQ(market.book(8), nullptr);
    EXPECT_EQ(market.book(65535), nullptr);
}

TEST(Market, OrdersArrayIsSharedAndStartsEmpty)
{
    memory::HugepageAllocator allocator{g_memory};
    Market                    market{allocator, STOCKS, ORDERS};

    ASSERT_EQ(market.orders().size(), ORDERS);
    for (const OrderEntry& entry : market.orders())
    {
        ASSERT_FALSE(entry.occupied);
    }

    (*market.book(7)).add({.ref = 42, .shares = 100, .price = 1'000'000, .side = Side::Buy});
    EXPECT_TRUE(market.orders()[42].occupied);
    EXPECT_EQ(market.orders()[42].remaining, 100u);
    EXPECT_NE((*market.book(9)).order(42), nullptr);
}

TEST(Market, BooksAreSeparate)
{
    memory::HugepageAllocator allocator{g_memory};
    Market                    market{allocator, STOCKS, ORDERS};

    (*market.book(7)).add({.ref = 1, .shares = 100, .price = 1'000'000, .side = Side::Buy});
    EXPECT_EQ((*market.book(7)).best_bid().qty, 100u);
    EXPECT_EQ((*market.book(9)).best_bid().count, 0u);
    EXPECT_EQ((*market.book(12)).best_bid().count, 0u);
}

TEST(Market, EverythingLivesInTheRegion)
{
    memory::HugepageAllocator allocator{g_memory};
    Market                    market{allocator, STOCKS, ORDERS};

    ASSERT_EQ(market.books().size(), STOCKS.size());
    for (const Book& book : market.books())
    {
        EXPECT_TRUE(inside(&book));
        EXPECT_TRUE(inside(&book.level(Side::Buy, 0)));
        EXPECT_TRUE(inside(&book.level(Side::Sell, book.levels() - 1)));
    }
    EXPECT_TRUE(inside(market.orders().data()));
    EXPECT_TRUE(inside(market.orders().data() + ORDERS - 1));
    EXPECT_EQ(market.book(9), &market.books()[1]);
}

TEST(Market, DuplicateLocateThrows)
{
    memory::HugepageAllocator            allocator{g_memory};
    constexpr std::array<StockConfig, 2> duplicate{{{.locate = 7, .close_price = 1'000'000, .tick = 100, .levels = 64},
                                                    {.locate = 7, .close_price = 1'000'000, .tick = 100, .levels = 64}}};
    EXPECT_THROW(Market(allocator, duplicate, ORDERS), std::invalid_argument);
}

TEST(Market, BadLevelsThrows)
{
    memory::HugepageAllocator            allocator{g_memory};
    constexpr std::array<StockConfig, 1> bad{{{.locate = 7, .close_price = 1'000'000, .tick = 100, .levels = 100}}};
    EXPECT_THROW(Market(allocator, bad, ORDERS), std::invalid_argument);
}

TEST(Market, BadMaxOrderRefThrows)
{
    memory::HugepageAllocator allocator{g_memory};
    EXPECT_THROW(Market(allocator, STOCKS, 0), std::invalid_argument);
    EXPECT_THROW(Market(allocator, STOCKS, kCacheLine / sizeof(OrderEntry) + 1), std::invalid_argument);
    EXPECT_THROW(Market(allocator, STOCKS, std::size_t{1} << 32), std::invalid_argument);
}

TEST(Market, OutOfRoomThrows)
{
    memory::HugepageAllocator allocator{std::span<std::byte>{g_memory}.first(LOCATES * 2 + 1024)};
    EXPECT_THROW(Market(allocator, STOCKS, ORDERS), std::length_error);
}
