/*
 * book_test: Book + PriceToLevel over plain cache-aligned arrays (no hugepage). Small configs,
 * valid messages only (the minimal book assumes them; #50 restores the checks).
 *
 *   PriceToLevel           ->  (x * magic) >> shift == x / tick, for many ticks and x up to 2^31
 *   add                    ->  joins the back of its level: qty, count, head, tail, prev/next links
 *   best bid / ask         ->  move on better adds; jump gaps when the best empties, including
 *                              gaps over many empty bitmap words
 *   X / E                  ->  shrink in place (keeps time priority); at 0 the order is removed
 *   D                      ->  unlinks from head, middle, tail
 *   U                      ->  old ref removed, new ref at the BACK (same price too), side kept;
 *                              new order is added before the old is removed, so best moves
 *                              straight to it (better), stays (same), or stops at it (worse);
 *                              with max_orders live, U adds into the spare slot (no crash)
 *   random 64-bit refs     ->  work like small ones (refs are only unique, not dense or increasing)
 *   free list              ->  the last freed slot is reused first
 *   duplicate ref          ->  second add ignored: no slot taken, level unchanged
 *   window                 ->  centred on close, close rounded to the tick, min clamps at 0,
 *                              bad config throws
 *   1M random ops          ->  matches a std::map + std::deque reference book (books cross too)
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
constexpr std::uint32_t TICK   = 100;
constexpr std::uint32_t LEVELS = 1024;
constexpr std::uint32_t MID    = LEVELS / 2;

// close $100.00 -> min_price = 1'000'000 - 512 * 100 = 948'800; level i = 948'800 + 100 * i.
constexpr StockConfig   STOCK{.locate = 1, .close_price = 1'000'000, .tick = TICK, .levels = LEVELS, .max_orders = 1u << 17};
constexpr std::uint32_t MIN_PRICE = 948'800;

alignas(kCacheLine) std::byte g_memory[8 << 20];

constexpr std::uint32_t price_at(std::uint32_t level)
{
    return MIN_PRICE + level * TICK;
}

Book make_book(const StockConfig& stock = STOCK)
{
    return Book{g_memory, stock};
}

std::uint32_t slot_of(const Book& book, std::uint64_t ref)
{
    const OrderRecordEntry* order = book.order(ref);
    return order == nullptr ? NO_SLOT : static_cast<std::uint32_t>(order - &book.record(0));
}

// the best level's index from its price, or NO_LEVEL if the side is empty.
std::uint32_t best_level(const Book& book, Side side, std::uint32_t min_price = MIN_PRICE, std::uint32_t tick = TICK)
{
    BestLevel best = side == Side::Buy ? book.best_bid() : book.best_ask();
    return best.count == 0 ? NO_LEVEL : (best.price - min_price) / tick;
}

using Line     = std::vector<std::pair<std::uint64_t, std::uint32_t>>;
using SlotRefs = std::unordered_map<std::uint32_t, std::uint64_t>;

SlotRefs slots_of(const Book& book, const std::vector<std::uint64_t>& refs)
{
    SlotRefs by_slot;
    for (std::uint64_t ref : refs)
    {
        std::uint32_t slot = slot_of(book, ref);
        if (slot != NO_SLOT)
        {
            by_slot[slot] = ref;
        }
    }
    return by_slot;
}

std::vector<std::uint64_t> small_refs()
{
    std::vector<std::uint64_t> refs;
    for (std::uint64_t ref = 1; ref <= 1000; ++ref)
    {
        refs.push_back(ref);
    }
    return refs;
}

// a level's orders, head to tail, as {ref, remaining}. also checks the prev links walk back the same way.
Line walk(const Book& book, Side side, std::uint32_t index, const SlotRefs& by_slot)
{
    const Level& level  = book.level(side, index);
    auto         ref_of = [&](std::uint32_t slot) {
        auto found = by_slot.find(slot);
        return found == by_slot.end() ? ~std::uint64_t{0} : (*found).second;
    };
    Line                       forward;
    std::vector<std::uint64_t> backward;
    for (std::uint32_t slot = level.head; slot != NO_SLOT; slot = book.record(slot).next)
    {
        forward.push_back({ref_of(slot), book.record(slot).remaining});
    }
    for (std::uint32_t slot = level.tail; slot != NO_SLOT; slot = book.record(slot).prev)
    {
        backward.push_back(ref_of(slot));
    }
    std::reverse(backward.begin(), backward.end());
    EXPECT_EQ(backward.size(), forward.size());
    for (std::size_t i = 0; i < std::min(backward.size(), forward.size()); ++i)
    {
        EXPECT_EQ(backward[i], forward[i].first);
    }
    return forward;
}

Line walk(const Book& book, Side side, std::uint32_t index)
{
    return walk(book, side, index, slots_of(book, small_refs()));
}

void add(Book& book, std::uint64_t ref, Side side, std::uint32_t level, std::uint32_t shares)
{
    book.add({.ref = ref, .shares = shares, .price = price_at(level), .side = side});
}
} // namespace

// ---------------------------------------------------------------------------------------------
// PriceToLevel

TEST(PriceToLevel, MatchesPlainDivision)
{
    for (std::uint32_t tick : {1u, 3u, 7u, 50u, 100u, 10'000u, 65'537u, MAX_WINDOW - 1})
    {
        PriceToLevel  price_to_level{tick};
        std::uint64_t mismatches = 0;
        for (std::uint32_t x = 0; x < (1u << 22); ++x)
        {
            mismatches += price_to_level.index(x) != x / tick;
        }
        for (std::uint32_t x = MAX_WINDOW - (1u << 20); x < MAX_WINDOW; ++x)
        {
            mismatches += price_to_level.index(x) != x / tick;
        }
        std::mt19937 rng{tick};
        for (int i = 0; i < (1 << 20); ++i)
        {
            std::uint32_t x = rng() % MAX_WINDOW;
            mismatches += price_to_level.index(x) != x / tick;
        }
        EXPECT_EQ(mismatches, 0u) << "tick " << tick;
    }
}

TEST(PriceToLevel, BadTickThrows)
{
    EXPECT_THROW(PriceToLevel{0}, std::invalid_argument);
    EXPECT_THROW(PriceToLevel{MAX_WINDOW}, std::invalid_argument);
}

// ---------------------------------------------------------------------------------------------
// layout + window

TEST(Book, StructsAre16Bytes)
{
    EXPECT_EQ(sizeof(OrderRecordEntry), 16u);
    EXPECT_EQ(sizeof(Level), 16u);
    EXPECT_EQ(sizeof(OrderMapEntry), 16u);
}

TEST(Book, WindowIsCenteredOnClose)
{
    Book book = make_book();
    book.add({.ref = 1, .shares = 10, .price = MIN_PRICE, .side = Side::Buy});
    book.add({.ref = 2, .shares = 10, .price = 1'000'000, .side = Side::Buy});
    add(book, 3, Side::Sell, LEVELS - 1, 10);
    EXPECT_EQ(book.level(Side::Buy, 0).count, 1u);
    EXPECT_EQ(book.level(Side::Buy, MID).count, 1u);
    EXPECT_EQ(book.level(Side::Sell, LEVELS - 1).count, 1u);
    EXPECT_EQ(book.best_bid().price, 1'000'000u);
    EXPECT_EQ(book.best_ask().price, price_at(LEVELS - 1));
}

TEST(Book, CloseIsRoundedDownToTheTick)
{
    StockConfig stock = STOCK;
    stock.close_price = 1'000'050;
    Book book         = make_book(stock);
    book.add({.ref = 1, .shares = 10, .price = 1'000'000, .side = Side::Buy});
    EXPECT_EQ(book.level(Side::Buy, MID).count, 1u);
}

TEST(Book, LowCloseClampsMinPriceAtZero)
{
    StockConfig stock = STOCK;
    stock.close_price = 10'000;
    Book book         = make_book(stock);
    book.add({.ref = 1, .shares = 10, .price = 0, .side = Side::Buy});
    book.add({.ref = 2, .shares = 10, .price = 10'000, .side = Side::Buy});
    EXPECT_EQ(book.level(Side::Buy, 0).count, 1u);
    EXPECT_EQ(book.level(Side::Buy, 100).count, 1u);
}

TEST(Book, BadConfigThrows)
{
    auto bad = [](auto change) {
        StockConfig stock = STOCK;
        change(stock);
        return stock;
    };
    EXPECT_THROW(make_book(bad([](StockConfig& s) { s.levels = 100; })), std::invalid_argument);
    EXPECT_THROW(make_book(bad([](StockConfig& s) { s.levels = 0; })), std::invalid_argument);
    EXPECT_THROW(make_book(bad([](StockConfig& s) { s.tick = 0; })), std::invalid_argument);
    // 65,536 levels x 32,768 = 2^31: window too wide for the 64-bit multiply to stay exact
    EXPECT_THROW(make_book(bad([](StockConfig& s) {
                     s.tick       = 1u << 15;
                     s.levels     = 1u << 16;
                     s.max_orders = 64;
                 })),
                 std::invalid_argument);
    // window would run past the largest uint32 price
    EXPECT_THROW(make_book(bad([](StockConfig& s) { s.close_price = 0xFFFF'FF00; })), std::invalid_argument);
    EXPECT_THROW(make_book(bad([](StockConfig& s) { s.max_orders = 0; })), std::invalid_argument);
    EXPECT_THROW(static_cast<void>(Book::book_bytes_required(bad([](StockConfig& s) { s.max_orders = NO_SLOT; }))), std::invalid_argument);
    EXPECT_THROW(static_cast<void>(Book::book_bytes_required(bad([](StockConfig& s) { s.max_orders = NO_SLOT - 1; }))), std::invalid_argument);

    std::span<std::byte> memory{g_memory};
    EXPECT_THROW((Book{memory.subspan(8), STOCK}), std::invalid_argument);
    EXPECT_THROW((Book{memory.first(Book::book_bytes_required(STOCK) - kCacheLine), STOCK}), std::invalid_argument);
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
    EXPECT_EQ(level.head, slot_of(book, 1));
    EXPECT_EQ(level.tail, slot_of(book, 3));
    EXPECT_EQ(walk(book, Side::Buy, 500), (Line{{1, 100}, {2, 200}, {3, 300}}));

    BestLevel bid = book.best_bid();
    EXPECT_EQ(bid.price, price_at(500));
    EXPECT_EQ(bid.qty, 600u);
    EXPECT_EQ(bid.count, 3u);
    EXPECT_EQ((*book.order(2)).side, Side::Buy);
    EXPECT_EQ((*book.order(2)).price, price_at(500));
    EXPECT_EQ(book.order_count(), 3u);
}

TEST(Book, BestMovesOnlyOnBetterOrEqualPrice)
{
    Book book = make_book();
    add(book, 1, Side::Buy, 500, 100);
    EXPECT_EQ(best_level(book, Side::Buy), 500u);
    add(book, 2, Side::Buy, 501, 100);
    EXPECT_EQ(best_level(book, Side::Buy), 501u);
    add(book, 3, Side::Buy, 499, 100);
    EXPECT_EQ(best_level(book, Side::Buy), 501u);
    add(book, 4, Side::Buy, 501, 100);
    EXPECT_EQ(best_level(book, Side::Buy), 501u);
    EXPECT_EQ(book.best_bid().qty, 200u);

    add(book, 5, Side::Sell, 520, 100);
    EXPECT_EQ(best_level(book, Side::Sell), 520u);
    add(book, 6, Side::Sell, 519, 100);
    EXPECT_EQ(best_level(book, Side::Sell), 519u);
    add(book, 7, Side::Sell, 525, 100);
    EXPECT_EQ(best_level(book, Side::Sell), 519u);
    EXPECT_EQ(book.best_ask().price, price_at(519));
}

TEST(Book, EmptySideHasNoLevel)
{
    Book book = make_book();
    EXPECT_EQ(best_level(book, Side::Buy), NO_LEVEL);
    EXPECT_EQ(best_level(book, Side::Sell), NO_LEVEL);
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

    book.reduce(2, 50);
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
    EXPECT_EQ(book.level(Side::Buy, 500).head, slot_of(book, 2));
    book.remove(5);
    EXPECT_EQ(walk(book, Side::Buy, 500), (Line{{2, 20}, {4, 40}}));
    EXPECT_EQ(book.level(Side::Buy, 500).tail, slot_of(book, 4));
    EXPECT_EQ(book.level(Side::Buy, 500).qty, 60u);

    book.remove(2);
    book.remove(4);
    const Level& level = book.level(Side::Buy, 500);
    EXPECT_EQ(level.qty, 0u);
    EXPECT_EQ(level.count, 0u);
    EXPECT_EQ(level.head, NO_SLOT);
    EXPECT_EQ(level.tail, NO_SLOT);
    EXPECT_EQ(best_level(book, Side::Buy), NO_LEVEL);
    EXPECT_EQ(book.order_count(), 0u);
}

// ---------------------------------------------------------------------------------------------
// U

TEST(Book, ReplaceAtSamePriceGoesToTheBack)
{
    Book book = make_book();
    add(book, 1, Side::Buy, 500, 100);
    add(book, 2, Side::Buy, 500, 200);
    add(book, 3, Side::Buy, 500, 300);

    book.replace({.old_ref = 1, .new_ref = 10, .shares = 100, .price = price_at(500)});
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
    EXPECT_EQ(best_level(book, Side::Sell), 518u);
}

TEST(Book, ReplaceWithMaxOrdersLiveUsesTheSpareSlot)
{
    Book book = make_book({.locate = 1, .close_price = 1'000'000, .tick = TICK, .levels = LEVELS, .max_orders = 4});
    add(book, 1, Side::Buy, 500, 10);
    add(book, 2, Side::Buy, 500, 20);
    add(book, 3, Side::Sell, 520, 30);
    add(book, 4, Side::Sell, 520, 40);

    std::uint64_t old_ref = 1;
    for (std::uint64_t ref = 100; ref < 110; ++ref)
    {
        book.replace({.old_ref = old_ref, .new_ref = ref, .shares = 15, .price = price_at(501)});
        EXPECT_EQ(book.order_count(), 4u);
        EXPECT_EQ(book.order(old_ref), nullptr);
        old_ref = ref;
    }
    EXPECT_EQ(best_level(book, Side::Buy), 501u);
    EXPECT_EQ(book.best_bid().qty, 15u);
    EXPECT_EQ(book.best_bid().count, 1u);
    EXPECT_EQ(walk(book, Side::Buy, 500, slots_of(book, {2})), (Line{{2, 20}}));
}

// ---------------------------------------------------------------------------------------------
// bitmap search

TEST(Book, ReplaceSoleBestToWorsePriceMovesBest)
{
    Book book = make_book();
    add(book, 1, Side::Buy, 100, 10);
    add(book, 2, Side::Buy, 500, 10);
    book.replace({.old_ref = 2, .new_ref = 3, .shares = 20, .price = price_at(499)});
    EXPECT_EQ(best_level(book, Side::Buy), 499u);
    EXPECT_EQ(book.best_bid().qty, 20u);
    EXPECT_EQ(book.level(Side::Buy, 500).count, 0u);

    add(book, 4, Side::Sell, 600, 10);
    book.replace({.old_ref = 4, .new_ref = 5, .shares = 10, .price = price_at(650)});
    EXPECT_EQ(best_level(book, Side::Sell), 650u);
}

TEST(Book, ReplaceSoleBestStopsAtABetterLevelInBetween)
{
    Book book = make_book();
    add(book, 1, Side::Buy, 495, 10);
    add(book, 2, Side::Buy, 500, 10);
    book.replace({.old_ref = 2, .new_ref = 3, .shares = 10, .price = price_at(400)});
    EXPECT_EQ(best_level(book, Side::Buy), 495u);
}

TEST(Book, ReplaceToABetterPriceBecomesBest)
{
    Book book = make_book();
    add(book, 1, Side::Buy, 500, 10);
    add(book, 2, Side::Buy, 490, 10);
    book.replace({.old_ref = 2, .new_ref = 3, .shares = 10, .price = price_at(510)});
    EXPECT_EQ(best_level(book, Side::Buy), 510u);
    EXPECT_EQ(book.level(Side::Buy, 490).count, 0u);
    EXPECT_EQ(book.order_count(), 2u);
}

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
        book.remove(ref);
        EXPECT_EQ(best_level(book, Side::Buy), expected[ref - 1]) << "after removing ref " << ref;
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
    EXPECT_EQ(best_level(book, Side::Sell), 127u);

    std::vector<std::pair<std::uint64_t, std::uint32_t>> steps{{2, 128}, {3, 520}, {1, 900}, {4, LEVELS - 1}, {5, NO_LEVEL}};
    for (auto [ref, next] : steps)
    {
        book.remove(ref);
        EXPECT_EQ(best_level(book, Side::Sell), next) << "after removing ref " << ref;
    }
}

TEST(Book, SearchCrossesFarGaps)
{
    // 65,536 levels = 1,024 bitmap words: gaps here span hundreds of empty words.
    // close 40,000, tick 1 -> min_price = 40,000 - 32,768 = 7,232.
    StockConfig             wide{.locate = 1, .close_price = 40'000, .tick = 1, .levels = 1u << 16, .max_orders = 1024};
    constexpr std::uint32_t WIDE_MIN = 7'232;
    Book                    book     = make_book(wide);

    std::vector<std::uint32_t> bids{65'000, 40'000, 4'096, 4'095, 0};
    for (std::uint32_t i = 0; i < bids.size(); ++i)
    {
        book.add({.ref = 100 + i, .shares = 10, .price = WIDE_MIN + bids[i], .side = Side::Buy});
    }
    std::vector<std::uint32_t> asks{1, 63, 64, 20'483, 65'535};
    for (std::uint32_t i = 0; i < asks.size(); ++i)
    {
        book.add({.ref = 200 + i, .shares = 10, .price = WIDE_MIN + asks[i], .side = Side::Sell});
    }

    for (std::uint32_t i = 0; i < bids.size(); ++i)
    {
        EXPECT_EQ(best_level(book, Side::Buy, WIDE_MIN, 1), bids[i]);
        book.remove(100 + i);
    }
    EXPECT_EQ(best_level(book, Side::Buy, WIDE_MIN, 1), NO_LEVEL);
    for (std::uint32_t i = 0; i < asks.size(); ++i)
    {
        EXPECT_EQ(best_level(book, Side::Sell, WIDE_MIN, 1), asks[i]);
        book.remove(200 + i);
    }
    EXPECT_EQ(best_level(book, Side::Sell, WIDE_MIN, 1), NO_LEVEL);
}

// ---------------------------------------------------------------------------------------------
// refs + slots

TEST(Book, RandomRefsWork)
{
    Book                       book = make_book();
    std::mt19937_64            rng{2026};
    std::vector<std::uint64_t> refs;
    for (int i = 0; i < 200; ++i)
    {
        refs.push_back(rng());
        book.add({.ref = refs.back(), .shares = 10, .price = price_at(400 + i % 50), .side = Side::Buy});
    }
    EXPECT_EQ(book.order_count(), 200u);
    for (std::uint64_t ref : refs)
    {
        ASSERT_NE(book.order(ref), nullptr);
    }
    for (std::size_t i = 0; i < refs.size(); i += 2)
    {
        book.remove(refs[i]);
    }
    EXPECT_EQ(book.order_count(), 100u);
    EXPECT_EQ(book.order(refs[0]), nullptr);
    ASSERT_NE(book.order(refs[1]), nullptr);
}

TEST(Book, FreedSlotIsReusedFirst)
{
    Book book = make_book();
    for (std::uint64_t ref = 1; ref <= 4; ++ref)
    {
        add(book, ref, Side::Buy, 500, 10);
    }
    std::uint32_t freed = slot_of(book, 2);
    book.remove(2);
    add(book, 6, Side::Buy, 500, 10);
    EXPECT_EQ(slot_of(book, 6), freed);
    EXPECT_EQ(walk(book, Side::Buy, 500), (Line{{1, 10}, {3, 10}, {4, 10}, {6, 10}}));
}

TEST(Book, DuplicateRefIsIgnored)
{
    Book book = make_book();
    add(book, 1, Side::Buy, 500, 100);
    add(book, 1, Side::Buy, 500, 100);
    EXPECT_EQ(book.order_count(), 1u);
    EXPECT_EQ(book.level(Side::Buy, 500).qty, 100u);
    EXPECT_EQ(book.level(Side::Buy, 500).count, 1u);

    book.remove(1);
    EXPECT_EQ(book.level(Side::Buy, 500).count, 0u);
    EXPECT_EQ(book.best_bid().count, 0u);

    add(book, 2, Side::Buy, 500, 10);
    EXPECT_EQ(walk(book, Side::Buy, 500), (Line{{2, 10}}));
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
};

struct RefLevel
{
    std::uint64_t             qty{0};
    std::deque<std::uint64_t> line;
};

class ReferenceBook
{
  public:
    void add(std::uint64_t ref, std::uint32_t shares, std::uint32_t price, Side side)
    {
        orders[ref]     = {side, price, shares};
        RefLevel& level = sides[static_cast<std::size_t>(side)][price];
        level.qty += shares;
        level.line.push_back(ref);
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
        sides[static_cast<std::size_t>(order.side)][order.price].qty -= shares;
    }

    void remove(std::uint64_t ref)
    {
        RefOrder order = orders.at(ref);
        orders.erase(ref);
        auto&     side  = sides[static_cast<std::size_t>(order.side)];
        RefLevel& level = side[order.price];
        level.qty -= order.remaining;
        level.line.erase(std::find(level.line.begin(), level.line.end(), ref));
        if (level.line.empty())
        {
            side.erase(order.price);
        }
    }

    BestLevel best(Side side) const
    {
        const auto& levels = sides[static_cast<std::size_t>(side)];
        if (levels.empty())
        {
            return {};
        }
        const auto& [price, level] = side == Side::Buy ? *levels.rbegin() : *levels.begin();
        return {price, static_cast<std::uint32_t>(level.qty), static_cast<std::uint32_t>(level.line.size())};
    }

    std::unordered_map<std::uint64_t, RefOrder> orders;
    std::map<std::uint32_t, RefLevel>           sides[2];
};

bool same(const BestLevel& a, const BestLevel& b)
{
    return a.count == b.count && (a.count == 0 || (a.price == b.price && a.qty == b.qty));
}

Line expected_line(const ReferenceBook& reference, const RefLevel& level)
{
    Line line;
    for (std::uint64_t ref : level.line)
    {
        line.push_back({ref, reference.orders.at(ref).remaining});
    }
    return line;
}

void expect_same_book(const Book& book, const ReferenceBook& reference)
{
    std::vector<std::uint64_t> live;
    for (const auto& [ref, order] : reference.orders)
    {
        live.push_back(ref);
    }
    SlotRefs by_slot = slots_of(book, live);
    ASSERT_EQ(book.order_count(), reference.orders.size());
    ASSERT_EQ(by_slot.size(), reference.orders.size());

    for (Side side : {Side::Buy, Side::Sell})
    {
        const auto& levels = reference.sides[static_cast<std::size_t>(side)];
        for (std::uint32_t index = 0; index < LEVELS; ++index)
        {
            auto found    = levels.find(price_at(index));
            Line expected = found == levels.end() ? Line{} : expected_line(reference, (*found).second);
            ASSERT_EQ(walk(book, side, index, by_slot), expected) << "side " << static_cast<int>(side) << " level " << index;
            std::uint64_t qty = found == levels.end() ? 0 : (*found).second.qty;
            ASSERT_EQ(book.level(side, index).qty, qty);
            ASSERT_EQ(book.level(side, index).count, expected.size());
        }
    }
}
} // namespace

TEST(Book, MatchesReferenceOverRandomOps)
{
    Book            book = make_book();
    ReferenceBook   reference;
    std::mt19937_64 rng{12345};

    std::vector<std::uint64_t>                     live;
    std::unordered_map<std::uint64_t, std::size_t> position;

    auto uniform  = [&](std::uint32_t lo, std::uint32_t hi) { return lo + static_cast<std::uint32_t>(rng() % (hi - lo + 1)); };
    auto new_ref  = [&] {
        std::uint64_t ref = rng();
        while (reference.orders.contains(ref))
        {
            ref = rng();
        }
        return ref;
    };
    auto track = [&](std::uint64_t ref) {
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
    // mostly near the inside (bids and asks overlap a little, so the book sometimes crosses),
    // ~10% deeper in the window.
    auto random_price = [&](Side side) {
        bool buy = side == Side::Buy;
        if (uniform(0, 99) < 10)
        {
            return price_at(buy ? uniform(0, MID - 41) : uniform(MID + 41, LEVELS - 1));
        }
        return price_at(buy ? uniform(MID - 40, MID + 3) : uniform(MID - 3, MID + 40));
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
        std::uint32_t roll = live.empty() ? 0 : uniform(0, 99);

        if (roll < 35 && live.size() < 60'000)
        {
            Side          side   = uniform(0, 1) == 0 ? Side::Buy : Side::Sell;
            std::uint32_t price  = random_price(side);
            std::uint32_t shares = uniform(1, 1000);
            std::uint64_t ref    = new_ref();
            book.add({.ref = ref, .shares = shares, .price = price, .side = side});
            reference.add(ref, shares, price, side);
            track(ref);
        }
        else if (roll < 55)
        {
            std::uint64_t ref    = live[rng() % live.size()];
            std::uint32_t shares = uniform(1, reference.orders.at(ref).remaining + 10);
            book.reduce(ref, shares);
            reference.reduce(ref, shares);
            sync_live(ref);
        }
        else if (roll < 78)
        {
            std::uint64_t ref = live[rng() % live.size()];
            book.remove(ref);
            reference.remove(ref);
            untrack(ref);
        }
        else if (roll < 88)
        {
            std::uint64_t old_ref = live[rng() % live.size()];
            Side          side    = reference.orders.at(old_ref).side;
            std::uint32_t price   = random_price(side);
            std::uint32_t shares  = uniform(1, 1000);
            std::uint64_t ref     = new_ref();
            book.replace({.old_ref = old_ref, .new_ref = ref, .shares = shares, .price = price});
            reference.remove(old_ref);
            untrack(old_ref);
            reference.add(ref, shares, price, side);
            track(ref);
        }
        else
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
            book.reduce(ref, shares);
            reference.reduce(ref, shares);
            sync_live(ref);
        }

        BestLevel bid_after = reference.best(Side::Buy);
        BestLevel ask_after = reference.best(Side::Sell);
        ASSERT_TRUE(same(book.best_bid(), bid_after)) << "op " << op;
        ASSERT_TRUE(same(book.best_ask(), ask_after)) << "op " << op;
        if (op % 10'000 == 0)
        {
            expect_same_book(book, reference);
            if (::testing::Test::HasFatalFailure())
            {
                return;
            }
        }
    }
    expect_same_book(book, reference);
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
    std::vector<std::uint64_t>                    refs;
    for (std::uint64_t ref = 1; ref <= N; ++ref)
    {
        refs.push_back(ref);
        if (ref % 3 == 0)
        {
            continue;
        }
        std::uint32_t remaining = shares_of(ref) - (ref % 3 == 1 ? 10 : 0);
        expected[{static_cast<int>(side_of(ref)), level_of(ref)}].push_back({ref, remaining});
    }
    SlotRefs by_slot = slots_of(book, refs);

    std::uint32_t best_bid = 0;
    std::uint32_t best_ask = NO_LEVEL;
    for (Side side : {Side::Buy, Side::Sell})
    {
        for (std::uint32_t index = 0; index < LEVELS; ++index)
        {
            auto found = expected.find({static_cast<int>(side), index});
            Line line  = found == expected.end() ? Line{} : (*found).second;
            ASSERT_EQ(walk(book, side, index, by_slot), line) << "level " << index;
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
    EXPECT_EQ(best_level(book, Side::Buy), best_bid);
    EXPECT_EQ(best_level(book, Side::Sell), best_ask);
    EXPECT_EQ(book.order_count(), N - N / 3);
}
