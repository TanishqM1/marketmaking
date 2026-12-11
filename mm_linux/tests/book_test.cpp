/*
 * book_test: Book + TickDivider over plain cache-aligned arrays (no hugepage).
 *
 *   TickDivider            ->  (x * magic) >> shift == x / tick, for many ticks and x up to 2^31
 *   add                    ->  joins the back of its level: qty, count, head, tail, prev/next links
 *   best bid / ask         ->  move on better adds; jump gaps (> 64 levels, word edges) when the best empties
 *   X / E                  ->  shrink in place (keeps time priority); at 0 the order is removed
 *   D                      ->  unlinks from head, middle, tail
 *   U                      ->  old ref removed, new ref at the BACK (same price too), side kept
 *   outside window / off tick  ->  stored with level OUTSIDE, counted, cleaned up by D
 *   unknown / duplicate / ref too big / bad shares / over-execute  ->  counted, book unchanged
 *   top_changed            ->  only when the best price or its qty/count changes
 *   window                 ->  close rounded to the tick, min clamps at 0, bad config throws
 *   1M random ops          ->  matches a std::map + std::deque reference book
 *   100k-order batch       ->  final state matches the expected levels exactly
 */
#include "book/book.hpp"
#include "platform/platform.hpp"

#include <gtest/gtest.h>

#include <algorithm>
#include <cstdint>
#include <deque>
#include <map>
#include <random>
#include <stdexcept>
#include <unordered_map>
#include <utility>
#include <vector>

using namespace mm;
using namespace mm::book;

namespace
{
constexpr std::size_t   ORDERS = std::size_t{1} << 20;
constexpr std::uint32_t TICK   = 100;
constexpr std::uint32_t LEVELS = 1024;
constexpr std::uint32_t MID    = LEVELS / 2;

// close $100.00 -> min_price = 1'000'000 - 512 * 100 = 948'800; level i = 948'800 + 100 * i.
constexpr StockConfig STOCK{.locate = 1, .close_price = 1'000'000, .tick = TICK, .levels = LEVELS};
constexpr std::uint32_t MIN_PRICE = 948'800;

alignas(kCacheLine) std::byte g_memory[1 << 20];
OrderEntry g_orders[ORDERS];

constexpr std::uint32_t price_at(std::uint32_t level)
{
    return MIN_PRICE + level * TICK;
}

// a fresh book over empty orders (Market does this clearing in mm).
Book make_book(const StockConfig& stock = STOCK)
{
    std::fill(std::begin(g_orders), std::end(g_orders), OrderEntry{});
    return Book{g_memory, g_orders, stock};
}

using Line = std::vector<std::pair<std::uint64_t, std::uint32_t>>;

// the level's orders, head to tail, as {ref, remaining}. also checks the prev links walk back the same way.
Line walk(const Book& book, Side side, std::uint32_t index)
{
    Line                       forward;
    std::vector<std::uint64_t> backward;
    const Level&               level = book.level(side, index);
    for (std::uint32_t ref = level.head; ref != NO_ORDER; ref = (*book.order(ref)).next)
    {
        forward.push_back({ref, (*book.order(ref)).remaining});
    }
    for (std::uint32_t ref = level.tail; ref != NO_ORDER; ref = (*book.order(ref)).prev)
    {
        backward.push_back(ref);
    }
    std::reverse(backward.begin(), backward.end());
    EXPECT_EQ(backward.size(), forward.size());
    for (std::size_t i = 0; i < std::min(backward.size(), forward.size()); ++i)
    {
        EXPECT_EQ(backward[i], forward[i].first);
    }
    return forward;
}

void add(Book& book, std::uint64_t ref, Side side, std::uint32_t level, std::uint32_t shares)
{
    book.add({.ref = ref, .shares = shares, .price = price_at(level), .side = side});
}
} // namespace

// ---------------------------------------------------------------------------------------------
// TickDivider

TEST(TickDivider, MatchesPlainDivision)
{
    for (std::uint32_t tick : {1u, 3u, 7u, 50u, 100u, 10'000u, 65'537u, MAX_WINDOW - 1})
    {
        TickDivider   divider{tick};
        std::uint64_t mismatches = 0;
        for (std::uint32_t x = 0; x < (1u << 22); ++x)
        {
            mismatches += divider.divide(x) != x / tick;
        }
        for (std::uint32_t x = MAX_WINDOW - (1u << 20); x < MAX_WINDOW; ++x)
        {
            mismatches += divider.divide(x) != x / tick;
        }
        std::mt19937 rng{tick};
        for (int i = 0; i < (1 << 20); ++i)
        {
            std::uint32_t x = rng() % MAX_WINDOW;
            mismatches += divider.divide(x) != x / tick;
        }
        EXPECT_EQ(mismatches, 0u) << "tick " << tick;
    }
}

TEST(TickDivider, BadTickThrows)
{
    EXPECT_THROW(TickDivider{0}, std::invalid_argument);
    EXPECT_THROW(TickDivider{MAX_WINDOW}, std::invalid_argument);
}

// ---------------------------------------------------------------------------------------------
// layout + window

TEST(Book, StructsAre16Bytes)
{
    EXPECT_EQ(sizeof(OrderEntry), 16u);
    EXPECT_EQ(sizeof(Level), 16u);
}

TEST(Book, WindowIsCenteredOnClose)
{
    Book book = make_book();
    EXPECT_EQ(book.min_price(), MIN_PRICE);
    EXPECT_EQ(book.price_of(MID), 1'000'000u);
    EXPECT_EQ(book.level_index(1'000'000), MID);
    EXPECT_EQ(book.level_index(MIN_PRICE), 0u);
    EXPECT_EQ(book.level_index(price_at(LEVELS - 1)), LEVELS - 1);
    EXPECT_EQ(book.level_index(price_at(LEVELS)), OUTSIDE);
    EXPECT_EQ(book.level_index(MIN_PRICE - TICK), OUTSIDE);
    EXPECT_EQ(book.level_index(1'000'050), OUTSIDE);
}

TEST(Book, CloseIsRoundedDownToTheTick)
{
    Book book = make_book({.locate = 1, .close_price = 1'000'050, .tick = TICK, .levels = LEVELS});
    EXPECT_EQ(book.price_of(MID), 1'000'000u);
}

TEST(Book, LowCloseClampsMinPriceAtZero)
{
    Book book = make_book({.locate = 1, .close_price = 10'000, .tick = TICK, .levels = LEVELS});
    EXPECT_EQ(book.min_price(), 0u);
    EXPECT_EQ(book.level_index(10'000), 100u);
}

TEST(Book, BadConfigThrows)
{
    EXPECT_THROW(make_book({.locate = 1, .close_price = 1'000'000, .tick = TICK, .levels = 100}), std::invalid_argument);
    EXPECT_THROW(make_book({.locate = 1, .close_price = 1'000'000, .tick = TICK, .levels = 0}), std::invalid_argument);
    EXPECT_THROW(make_book({.locate = 1, .close_price = 1'000'000, .tick = 0, .levels = LEVELS}), std::invalid_argument);
    // 65,536 levels x 32,768 = 2^31: window too wide for the 64-bit multiply to stay exact
    EXPECT_THROW(make_book({.locate = 1, .close_price = 1'000'000, .tick = 1u << 15, .levels = 1u << 16}),
                 std::invalid_argument);
    // window would run past the largest uint32 price
    EXPECT_THROW(make_book({.locate = 1, .close_price = 0xFFFF'FF00, .tick = TICK, .levels = LEVELS}), std::invalid_argument);

    std::span<std::byte> memory{g_memory};
    EXPECT_THROW((Book{memory.subspan(8), g_orders, STOCK}), std::invalid_argument);
    EXPECT_THROW((Book{memory.first(Book::bytes_required(LEVELS) - kCacheLine), g_orders, STOCK}), std::invalid_argument);
    EXPECT_THROW((Book{memory, std::span<OrderEntry>{}, STOCK}), std::invalid_argument);
}

// ---------------------------------------------------------------------------------------------
// add + best

TEST(Book, AddBuildsAFifoLevel)
{
    Book book = make_book();
    add(book, 1, Side::Buy, 500, 100);
    add(book, 2, Side::Buy, 500, 200);
    add(book, 3, Side::Buy, 500, 300);

    const Level& level = book.level(Side::Buy, 500);
    EXPECT_EQ(level.qty, 600u);
    EXPECT_EQ(level.count, 3u);
    EXPECT_EQ(level.head, 1u);
    EXPECT_EQ(level.tail, 3u);
    EXPECT_EQ(walk(book, Side::Buy, 500), (Line{{1, 100}, {2, 200}, {3, 300}}));

    Quote bid = book.best_bid();
    EXPECT_EQ(bid.price, price_at(500));
    EXPECT_EQ(bid.qty, 600u);
    EXPECT_EQ(bid.count, 3u);
    EXPECT_EQ((*book.order(2)).side, Side::Buy);
    EXPECT_EQ((*book.order(2)).level, 500u);
}

TEST(Book, BestMovesOnlyOnBetterOrEqualPrice)
{
    Book book = make_book();
    EXPECT_TRUE(book.add({.ref = 1, .shares = 100, .price = price_at(500), .side = Side::Buy}).top_changed);
    EXPECT_TRUE(book.add({.ref = 2, .shares = 100, .price = price_at(501), .side = Side::Buy}).top_changed);
    EXPECT_FALSE(book.add({.ref = 3, .shares = 100, .price = price_at(499), .side = Side::Buy}).top_changed);
    EXPECT_TRUE(book.add({.ref = 4, .shares = 100, .price = price_at(501), .side = Side::Buy}).top_changed);
    EXPECT_EQ(book.best_level(Side::Buy), 501u);
    EXPECT_EQ(book.best_bid().qty, 200u);

    EXPECT_TRUE(book.add({.ref = 5, .shares = 100, .price = price_at(520), .side = Side::Sell}).top_changed);
    EXPECT_TRUE(book.add({.ref = 6, .shares = 100, .price = price_at(519), .side = Side::Sell}).top_changed);
    EXPECT_FALSE(book.add({.ref = 7, .shares = 100, .price = price_at(525), .side = Side::Sell}).top_changed);
    EXPECT_EQ(book.best_level(Side::Sell), 519u);
    EXPECT_EQ(book.best_ask().price, price_at(519));
}

TEST(Book, EmptySideHasNoLevel)
{
    Book book = make_book();
    EXPECT_EQ(book.best_level(Side::Buy), NO_LEVEL);
    EXPECT_EQ(book.best_level(Side::Sell), NO_LEVEL);
    EXPECT_EQ(book.best_bid().count, 0u);
    EXPECT_EQ(book.best_ask().qty, 0u);
}

// ---------------------------------------------------------------------------------------------
// X / E / D

TEST(Book, CancelKeepsTimePriority)
{
    Book book = make_book();
    add(book, 1, Side::Buy, 500, 100);
    add(book, 2, Side::Buy, 500, 200);
    add(book, 3, Side::Buy, 500, 300);

    EXPECT_TRUE(book.reduce(2, 50).top_changed);
    EXPECT_EQ(walk(book, Side::Buy, 500), (Line{{1, 100}, {2, 150}, {3, 300}}));
    EXPECT_EQ(book.level(Side::Buy, 500).qty, 550u);
    EXPECT_EQ(book.level(Side::Buy, 500).count, 3u);
}

TEST(Book, ExecutePartialThenFull)
{
    Book book = make_book();
    add(book, 1, Side::Sell, 520, 100);
    add(book, 2, Side::Sell, 520, 200);

    book.reduce(1, 40);
    EXPECT_EQ(walk(book, Side::Sell, 520), (Line{{1, 60}, {2, 200}}));
    book.reduce(1, 60);
    EXPECT_EQ(book.order(1), nullptr);
    EXPECT_EQ(walk(book, Side::Sell, 520), (Line{{2, 200}}));
    EXPECT_EQ(book.best_ask().qty, 200u);
    EXPECT_EQ(book.best_ask().count, 1u);
    EXPECT_EQ(book.counters().over_execute, 0u);
}

TEST(Book, DeleteFromMiddleHeadTail)
{
    Book book = make_book();
    for (std::uint64_t ref = 1; ref <= 5; ++ref)
    {
        add(book, ref, Side::Buy, 500, static_cast<std::uint32_t>(ref * 10));
    }

    book.remove(3);
    EXPECT_EQ(walk(book, Side::Buy, 500), (Line{{1, 10}, {2, 20}, {4, 40}, {5, 50}}));
    book.remove(1);
    EXPECT_EQ(walk(book, Side::Buy, 500), (Line{{2, 20}, {4, 40}, {5, 50}}));
    EXPECT_EQ(book.level(Side::Buy, 500).head, 2u);
    book.remove(5);
    EXPECT_EQ(walk(book, Side::Buy, 500), (Line{{2, 20}, {4, 40}}));
    EXPECT_EQ(book.level(Side::Buy, 500).tail, 4u);
    EXPECT_EQ(book.level(Side::Buy, 500).qty, 60u);

    book.remove(2);
    EXPECT_TRUE(book.remove(4).top_changed);
    const Level& level = book.level(Side::Buy, 500);
    EXPECT_EQ(level.qty, 0u);
    EXPECT_EQ(level.count, 0u);
    EXPECT_EQ(level.head, NO_ORDER);
    EXPECT_EQ(level.tail, NO_ORDER);
    EXPECT_EQ(book.best_level(Side::Buy), NO_LEVEL);
}

// ---------------------------------------------------------------------------------------------
// U

TEST(Book, ReplaceAtSamePriceGoesToTheBack)
{
    Book book = make_book();
    add(book, 1, Side::Buy, 500, 100);
    add(book, 2, Side::Buy, 500, 200);
    add(book, 3, Side::Buy, 500, 300);

    EXPECT_TRUE(book.replace({.old_ref = 1, .new_ref = 10, .shares = 100, .price = price_at(500)}).top_changed);
    EXPECT_EQ(book.order(1), nullptr);
    EXPECT_EQ(walk(book, Side::Buy, 500), (Line{{2, 200}, {3, 300}, {10, 100}}));
    EXPECT_EQ((*book.order(10)).side, Side::Buy);
}

TEST(Book, ReplaceAtNewPriceMovesLevelAndKeepsSide)
{
    Book book = make_book();
    add(book, 1, Side::Sell, 520, 100);
    add(book, 2, Side::Sell, 520, 200);

    book.replace({.old_ref = 2, .new_ref = 20, .shares = 50, .price = price_at(518)});
    EXPECT_EQ(walk(book, Side::Sell, 520), (Line{{1, 100}}));
    EXPECT_EQ(walk(book, Side::Sell, 518), (Line{{20, 50}}));
    EXPECT_EQ((*book.order(20)).side, Side::Sell);
    EXPECT_EQ(book.best_level(Side::Sell), 518u);
}

// ---------------------------------------------------------------------------------------------
// bitmap search

TEST(Book, BestBidJumpsGaps)
{
    Book book = make_book();
    add(book, 1, Side::Buy, 500, 100);
    add(book, 2, Side::Buy, 300, 100);
    add(book, 3, Side::Buy, 64, 100);
    add(book, 4, Side::Buy, 63, 100);
    add(book, 5, Side::Buy, 0, 100);

    std::vector<std::uint32_t> expected{300, 64, 63, 0, NO_LEVEL};
    for (std::uint64_t ref = 1; ref <= 5; ++ref)
    {
        EXPECT_TRUE(book.remove(ref).top_changed);
        EXPECT_EQ(book.best_level(Side::Buy), expected[ref - 1]) << "after removing ref " << ref;
    }
}

TEST(Book, BestAskJumpsGaps)
{
    Book book = make_book();
    add(book, 1, Side::Sell, 520, 100);
    add(book, 2, Side::Sell, 127, 100);
    add(book, 3, Side::Sell, 128, 100);
    add(book, 4, Side::Sell, 900, 100);
    add(book, 5, Side::Sell, LEVELS - 1, 100);
    EXPECT_EQ(book.best_level(Side::Sell), 127u);

    std::vector<std::pair<std::uint64_t, std::uint32_t>> steps{{2, 128}, {3, 520}, {1, 900}, {4, LEVELS - 1}, {5, NO_LEVEL}};
    for (auto [ref, next] : steps)
    {
        book.remove(ref);
        EXPECT_EQ(book.best_level(Side::Sell), next) << "after removing ref " << ref;
    }
}

TEST(Book, TopChangedOnlyAtTheBest)
{
    Book book = make_book();
    add(book, 1, Side::Buy, 500, 100);
    add(book, 2, Side::Buy, 490, 100);
    add(book, 3, Side::Buy, 490, 100);
    add(book, 4, Side::Sell, 520, 100);

    EXPECT_FALSE(book.reduce(2, 10).top_changed);
    EXPECT_FALSE(book.remove(2).top_changed);
    EXPECT_FALSE(book.replace({.old_ref = 3, .new_ref = 30, .shares = 10, .price = price_at(480)}).top_changed);
    EXPECT_TRUE(book.reduce(1, 10).top_changed);
    EXPECT_TRUE(book.reduce(4, 10).top_changed);
}

// ---------------------------------------------------------------------------------------------
// bad input: handled + counted

TEST(Book, OutsideWindowIsStoredCountedAndCleanedUp)
{
    Book book = make_book();
    EXPECT_FALSE(book.add({.ref = 7, .shares = 100, .price = 10'000, .side = Side::Buy}).top_changed);
    EXPECT_FALSE(book.add({.ref = 8, .shares = 100, .price = price_at(LEVELS), .side = Side::Sell}).top_changed);
    EXPECT_FALSE(book.add({.ref = 9, .shares = 100, .price = price_at(500) + 50, .side = Side::Buy}).top_changed);
    EXPECT_EQ(book.counters().outside, 3u);
    ASSERT_NE(book.order(7), nullptr);
    EXPECT_EQ((*book.order(7)).level, OUTSIDE);
    EXPECT_EQ(book.best_level(Side::Buy), NO_LEVEL);
    EXPECT_EQ(book.best_level(Side::Sell), NO_LEVEL);

    EXPECT_FALSE(book.reduce(7, 30).top_changed);
    EXPECT_EQ((*book.order(7)).remaining, 70u);
    EXPECT_FALSE(book.remove(7).top_changed);
    book.reduce(8, 100);
    book.replace({.old_ref = 9, .new_ref = 90, .shares = 100, .price = price_at(500)});

    EXPECT_EQ(book.order(7), nullptr);
    EXPECT_EQ(book.order(8), nullptr);
    EXPECT_EQ(book.order(9), nullptr);
    EXPECT_EQ(book.best_bid().qty, 100u);
    EXPECT_EQ(book.counters().unknown_ref, 0u);
}

TEST(Book, UnknownRefIsCounted)
{
    Book book = make_book();
    add(book, 1, Side::Buy, 500, 100);

    EXPECT_FALSE(book.reduce(99, 10).top_changed);
    EXPECT_FALSE(book.remove(99).top_changed);
    EXPECT_FALSE(book.replace({.old_ref = 99, .new_ref = 100, .shares = 10, .price = price_at(500)}).top_changed);
    EXPECT_EQ(book.counters().unknown_ref, 3u);
    EXPECT_EQ(book.order(100), nullptr);
    EXPECT_EQ(book.best_bid().qty, 100u);
}

TEST(Book, DuplicateRefIsCounted)
{
    Book book = make_book();
    add(book, 1, Side::Buy, 500, 100);
    EXPECT_FALSE(book.add({.ref = 1, .shares = 500, .price = price_at(501), .side = Side::Buy}).top_changed);
    EXPECT_EQ(book.counters().duplicate_ref, 1u);
    EXPECT_EQ(walk(book, Side::Buy, 500), (Line{{1, 100}}));
    EXPECT_EQ(book.best_level(Side::Buy), 500u);
}

TEST(Book, RefTooBigIsCounted)
{
    Book book = make_book();
    book.add({.ref = ORDERS, .shares = 100, .price = price_at(500), .side = Side::Buy});
    book.reduce(ORDERS, 10);
    book.remove(std::uint64_t{1} << 40);
    EXPECT_EQ(book.counters().ref_too_big, 3u);
    EXPECT_EQ(book.best_level(Side::Buy), NO_LEVEL);
}

TEST(Book, BadSharesIsCounted)
{
    Book book = make_book();
    book.add({.ref = 1, .shares = 0, .price = price_at(500), .side = Side::Buy});
    book.add({.ref = 2, .shares = MAX_SHARES + 1, .price = price_at(500), .side = Side::Buy});
    EXPECT_EQ(book.counters().bad_shares, 2u);
    EXPECT_EQ(book.order(1), nullptr);
    EXPECT_EQ(book.order(2), nullptr);
}

TEST(Book, OverExecuteRemovesAndCounts)
{
    Book book = make_book();
    add(book, 1, Side::Buy, 500, 100);
    EXPECT_TRUE(book.reduce(1, 150).top_changed);
    EXPECT_EQ(book.counters().over_execute, 1u);
    EXPECT_EQ(book.order(1), nullptr);
    EXPECT_EQ(book.best_level(Side::Buy), NO_LEVEL);
}

// ---------------------------------------------------------------------------------------------
// differential: 1M random ops vs a slow, obviously-correct book

namespace
{
struct RefOrder
{
    Side          side;
    std::uint32_t price;
    std::uint32_t remaining;
    bool          outside;
};

struct RefLevel
{
    std::uint64_t             qty{0};
    std::deque<std::uint64_t> line;
};

class ReferenceBook
{
  public:
    bool outside(std::uint32_t price) const
    {
        return price < MIN_PRICE || price >= MIN_PRICE + LEVELS * TICK || (price - MIN_PRICE) % TICK != 0;
    }

    void add(std::uint64_t ref, std::uint32_t shares, std::uint32_t price, Side side)
    {
        bool out    = outside(price);
        orders[ref] = {side, price, shares, out};
        if (!out)
        {
            RefLevel& level = sides[static_cast<std::size_t>(side)][price];
            level.qty += shares;
            level.line.push_back(ref);
        }
    }

    void reduce(std::uint64_t ref, std::uint32_t shares)
    {
        RefOrder& order = orders.at(ref);
        if (shares >= order.remaining)
        {
            remove(ref);
            return;
        }
        order.remaining -= shares;
        if (!order.outside)
        {
            sides[static_cast<std::size_t>(order.side)][order.price].qty -= shares;
        }
    }

    void remove(std::uint64_t ref)
    {
        RefOrder order = orders.at(ref);
        orders.erase(ref);
        if (order.outside)
        {
            return;
        }
        auto&     side  = sides[static_cast<std::size_t>(order.side)];
        RefLevel& level = side[order.price];
        level.qty -= order.remaining;
        level.line.erase(std::find(level.line.begin(), level.line.end(), ref));
        if (level.line.empty())
        {
            side.erase(order.price);
        }
    }

    Quote best(Side side) const
    {
        const auto& levels = sides[static_cast<std::size_t>(side)];
        if (levels.empty())
        {
            return {};
        }
        const auto& [price, level] = side == Side::Buy ? *levels.rbegin() : *levels.begin();
        return {price, static_cast<std::uint32_t>(level.qty), static_cast<std::uint32_t>(level.line.size())};
    }

    std::unordered_map<std::uint64_t, RefOrder>  orders;
    std::map<std::uint32_t, RefLevel>            sides[2];
};

bool same(const Quote& a, const Quote& b)
{
    return a.count == b.count && (a.count == 0 || (a.price == b.price && a.qty == b.qty));
}

void expect_same_levels(const Book& book, const ReferenceBook& reference)
{
    for (Side side : {Side::Buy, Side::Sell})
    {
        const auto& levels = reference.sides[static_cast<std::size_t>(side)];
        for (std::uint32_t index = 0; index < LEVELS; ++index)
        {
            Line expected;
            auto found = levels.find(price_at(index));
            if (found != levels.end())
            {
                for (std::uint64_t ref : (*found).second.line)
                {
                    expected.push_back({ref, reference.orders.at(ref).remaining});
                }
            }
            ASSERT_EQ(walk(book, side, index), expected) << "side " << static_cast<int>(side) << " level " << index;
            std::uint64_t qty = found == levels.end() ? 0 : (*found).second.qty;
            ASSERT_EQ(book.level(side, index).qty, qty);
            ASSERT_EQ(book.level(side, index).count, expected.size());
        }
    }
}
} // namespace

TEST(Book, MatchesReferenceOverRandomOps)
{
    Book          book = make_book();
    ReferenceBook reference;
    std::mt19937  rng{12345};

    std::vector<std::uint64_t>                     live;
    std::unordered_map<std::uint64_t, std::size_t> position;
    std::uint64_t                                  next_ref = 1;

    auto uniform = [&](std::uint32_t lo, std::uint32_t hi) { return lo + static_cast<std::uint32_t>(rng() % (hi - lo + 1)); };
    auto track   = [&](std::uint64_t ref) {
        position[ref] = live.size();
        live.push_back(ref);
    };
    auto untrack = [&](std::uint64_t ref) {
        std::size_t at = position.at(ref);
        position[live.back()] = at;
        live[at]              = live.back();
        live.pop_back();
        position.erase(ref);
    };
    auto random_price = [&](Side side) {
        std::uint32_t roll = uniform(0, 99);
        if (roll < 3)
        {
            std::uint32_t junk[] = {100, price_at(LEVELS) + TICK * 5, price_at(MID - 3) + 50};
            return junk[uniform(0, 2)];
        }
        bool near = roll < 93;
        if (side == Side::Buy)
        {
            return price_at(near ? uniform(MID - 40, MID - 1) : uniform(0, MID - 41));
        }
        return price_at(near ? uniform(MID, MID + 39) : uniform(MID + 40, LEVELS - 1));
    };
    auto sync_live = [&](std::uint64_t ref) {
        if (position.contains(ref) && !reference.orders.contains(ref))
        {
            untrack(ref);
        }
    };

    constexpr int OPS = 1'000'000;
    for (int op = 0; op < OPS; ++op)
    {
        Quote      bid_before = reference.best(Side::Buy);
        Quote      ask_before = reference.best(Side::Sell);
        BookUpdate update{false};
        std::uint32_t roll = live.empty() ? 0 : uniform(0, 99);

        if (roll < 35)
        {
            Side          side   = uniform(0, 1) == 0 ? Side::Buy : Side::Sell;
            std::uint32_t price  = random_price(side);
            std::uint32_t shares = uniform(1, 1000);
            update               = book.add({.ref = next_ref, .shares = shares, .price = price, .side = side});
            reference.add(next_ref, shares, price, side);
            track(next_ref++);
        }
        else if (roll < 55)
        {
            std::uint64_t ref    = live[rng() % live.size()];
            std::uint32_t shares = uniform(1, reference.orders.at(ref).remaining + 10);
            update               = book.reduce(ref, shares);
            reference.reduce(ref, shares);
            sync_live(ref);
        }
        else if (roll < 78)
        {
            std::uint64_t ref = live[rng() % live.size()];
            update            = book.remove(ref);
            reference.remove(ref);
            untrack(ref);
        }
        else if (roll < 88)
        {
            std::uint64_t old_ref = live[rng() % live.size()];
            Side          side    = reference.orders.at(old_ref).side;
            std::uint32_t price   = random_price(side);
            std::uint32_t shares  = uniform(1, 1000);
            update = book.replace({.old_ref = old_ref, .new_ref = next_ref, .shares = shares, .price = price});
            reference.remove(old_ref);
            untrack(old_ref);
            reference.add(next_ref, shares, price, side);
            track(next_ref++);
        }
        else if (roll < 96)
        {
            Side        side   = uniform(0, 1) == 0 ? Side::Buy : Side::Sell;
            const auto& levels = reference.sides[static_cast<std::size_t>(side)];
            if (levels.empty())
            {
                continue;
            }
            const RefLevel& best   = side == Side::Buy ? (*levels.rbegin()).second : (*levels.begin()).second;
            std::uint64_t   ref    = best.line.front();
            std::uint32_t   shares = uniform(1, reference.orders.at(ref).remaining);
            update                 = book.reduce(ref, shares);
            reference.reduce(ref, shares);
            sync_live(ref);
        }
        else
        {
            std::uint64_t never_added = ORDERS - 1 - uniform(0, 99);
            update                    = uniform(0, 1) == 0 ? book.reduce(never_added, 10) : book.remove(never_added);
        }

        Quote bid_after = reference.best(Side::Buy);
        Quote ask_after = reference.best(Side::Sell);
        ASSERT_TRUE(same(book.best_bid(), bid_after)) << "op " << op;
        ASSERT_TRUE(same(book.best_ask(), ask_after)) << "op " << op;
        if (!same(bid_before, bid_after) || !same(ask_before, ask_after))
        {
            ASSERT_TRUE(update.top_changed) << "op " << op << ": top moved but top_changed was false";
        }
        if (op % 10000 == 0)
        {
            expect_same_levels(book, reference);
            if (::testing::Test::HasFatalFailure())
            {
                return;
            }
        }
        ASSERT_LT(next_ref, ORDERS - 100);
    }
    expect_same_levels(book, reference);
    EXPECT_EQ(book.counters().duplicate_ref, 0u);
    EXPECT_EQ(book.counters().ref_too_big, 0u);
    EXPECT_GT(book.counters().unknown_ref, 0u);
    EXPECT_GT(book.counters().outside, 0u);
    EXPECT_GT(book.counters().over_execute, 0u);
}

// ---------------------------------------------------------------------------------------------
// large batch: 100k orders, then a fixed pattern of deletes and cancels; check the final book.

TEST(Book, LargeBatchFinalState)
{
    Book                    book = make_book();
    constexpr std::uint64_t N    = 100'000;

    auto side_of   = [](std::uint64_t ref) { return ref % 2 == 1 ? Side::Buy : Side::Sell; };
    auto level_of  = [](std::uint64_t ref) {
        return ref % 2 == 1 ? 300 + static_cast<std::uint32_t>(ref % 200) : MID + 1 + static_cast<std::uint32_t>(ref % 200);
    };
    auto shares_of = [](std::uint64_t ref) { return 100 + static_cast<std::uint32_t>(ref % 7); };

    for (std::uint64_t ref = 1; ref <= N; ++ref)
    {
        add(book, ref, side_of(ref), level_of(ref), shares_of(ref));
    }
    for (std::uint64_t ref = 1; ref <= N; ++ref)
    {
        if (ref % 3 == 0)
        {
            book.remove(ref);
        }
        else if (ref % 3 == 1)
        {
            book.reduce(ref, 10);
        }
    }

    std::map<std::pair<int, std::uint32_t>, Line> expected;
    for (std::uint64_t ref = 1; ref <= N; ++ref)
    {
        if (ref % 3 == 0)
        {
            continue;
        }
        std::uint32_t remaining = shares_of(ref) - (ref % 3 == 1 ? 10 : 0);
        expected[{static_cast<int>(side_of(ref)), level_of(ref)}].push_back({ref, remaining});
    }

    std::uint32_t best_bid = 0;
    std::uint32_t best_ask = NO_LEVEL;
    for (Side side : {Side::Buy, Side::Sell})
    {
        for (std::uint32_t index = 0; index < LEVELS; ++index)
        {
            auto found = expected.find({static_cast<int>(side), index});
            Line line  = found == expected.end() ? Line{} : (*found).second;
            ASSERT_EQ(walk(book, side, index), line) << "level " << index;
            std::uint32_t qty = 0;
            for (const auto& [ref, remaining] : line)
            {
                qty += remaining;
            }
            ASSERT_EQ(book.level(side, index).qty, qty);
            if (!line.empty())
            {
                best_bid = side == Side::Buy ? std::max(best_bid, index) : best_bid;
                best_ask = side == Side::Sell ? std::min(best_ask, index) : best_ask;
            }
        }
    }
    EXPECT_EQ(book.best_level(Side::Buy), best_bid);
    EXPECT_EQ(book.best_level(Side::Sell), best_ask);
    EXPECT_EQ(book.counters().unknown_ref, 0u);
    EXPECT_EQ(book.counters().outside, 0u);
}
