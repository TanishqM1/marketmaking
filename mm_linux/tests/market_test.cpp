/*
 * market_test: Market over a plain cache-aligned array (no hugepage).
 *
 *   traded locate     ->  its own OrderMap, with the configured capacity
 *   untraded locate   ->  nullptr
 *   maps are separate ->  an order in one stock's map isn't in another's
 *   the vector        ->  capacity() == size() after startup (reserved once, never grows)
 *   duplicate locate / bad capacity  ->  invalid_argument;  out of room  ->  length_error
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
    {.locate = 7, .order_capacity = 1024},
    {.locate = 9, .order_capacity = 64},
    {.locate = 12, .order_capacity = 4096},
}};
} // namespace

TEST(Market, TradedLocatesGetTheirMap)
{
    memory::HugepageAllocator allocator{g_memory};
    Market                    market{allocator, STOCKS};

    for (const StockConfig& stock : STOCKS)
    {
        OrderMap* map = market.order_map(stock.locate);
        ASSERT_NE(map, nullptr);
        EXPECT_EQ((*map).capacity(), stock.order_capacity);
        EXPECT_EQ((*map).size(), 0u);
    }
}

TEST(Market, UntradedLocatesAreNull)
{
    memory::HugepageAllocator allocator{g_memory};
    Market                    market{allocator, STOCKS};

    EXPECT_EQ(market.order_map(0), nullptr);
    EXPECT_EQ(market.order_map(8), nullptr);
    EXPECT_EQ(market.order_map(65535), nullptr);
}

TEST(Market, MapsAreSeparate)
{
    memory::HugepageAllocator allocator{g_memory};
    Market                    market{allocator, STOCKS};

    ASSERT_TRUE((*market.order_map(7)).insert({.ref = 1, .shares = 100, .price = 1'000'000, .side = Side::Buy}));
    EXPECT_NE((*market.order_map(7)).find(1), nullptr);
    EXPECT_EQ((*market.order_map(9)).find(1), nullptr);
    EXPECT_EQ((*market.order_map(12)).find(1), nullptr);
}

TEST(Market, VectorNeverGrows)
{
    memory::HugepageAllocator allocator{g_memory};
    Market                    market{allocator, STOCKS};

    EXPECT_EQ(market.order_maps().size(), STOCKS.size());
    EXPECT_EQ(market.order_maps().capacity(), STOCKS.size());
}

TEST(Market, DuplicateLocateThrows)
{
    memory::HugepageAllocator            allocator{g_memory};
    constexpr std::array<StockConfig, 2> duplicate{{{.locate = 7, .order_capacity = 64}, {.locate = 7, .order_capacity = 64}}};
    EXPECT_THROW(Market(allocator, duplicate), std::invalid_argument);
}

TEST(Market, BadCapacityThrows)
{
    memory::HugepageAllocator            allocator{g_memory};
    constexpr std::array<StockConfig, 1> bad{{{.locate = 7, .order_capacity = 1000}}};
    EXPECT_THROW(Market(allocator, bad), std::invalid_argument);
}

TEST(Market, OutOfRoomThrows)
{
    memory::HugepageAllocator            allocator{std::span<std::byte>{g_memory}.first(LOCATES * 2 + 1024)};
    constexpr std::array<StockConfig, 1> big{{{.locate = 7, .order_capacity = 1024}}};
    EXPECT_THROW(Market(allocator, big), std::length_error);
}
