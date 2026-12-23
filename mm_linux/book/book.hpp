/*
 * book/book: one stock's L3 order book, price-time priority (Nasdaq ITCH).
 *
 *   ref -> order:   m_order_map (hash, ref -> record slot)  ->  m_order_records[slot]
 *        OrderRecordEntry 16 B: [ remaining :31  side :1 | price | prev slot | next slot ]
 *        free record slots are chained through next, starting at m_next_free_record_slot
 *        (LIFO: the last freed slot is reused first)
 *
 *   price -> level:  one Level per tick over the window
 *        [level_zero_price, level_zero_price + levels * tick), per side,
 *        plus m_nonempty_levels (1 bit per level: does it hold any orders?)
 *
 *        Level 16 B:  [ qty | count | head slot | tail slot ]
 *
 *   one level, FIFO:   head -> [slot 7: 100] <-> [slot 2: 200] <-> [slot 9: 50] <- tail
 *        add      -> joins at tail          (A, F, and the new half of U)
 *        reduce   -> shrinks in place       (E, C, X); at 0 it is removed
 *        remove   -> unlinks from anywhere  (D, and the old half of U)
 *        U = erase the old ref from the map, add the new order, then remove the old one. adding
 *        first moves the best straight to the new order, so the bitmap scan stops there. for that
 *        moment both orders hold a slot, so the pool has max_orders + 1 slots: U works with
 *        max_orders live.
 *
 *   window: level_zero_price = close (rounded down to the tick) - levels/2 ticks, or 0.
 *   price -> level:  x = price - level_zero_price,  level = (x * magic) >> shift   (PriceToLevel)
 *        shift = 32 + bit_width(tick), magic = ceil(2^shift / tick): exact for every x < 2^31.
 *
 *   best: cached per side in m_best_level. when the best level empties, the next one is found by
 *   scanning m_nonempty_levels one 64-bit word at a time.
 *
 *   minimal book: every message is assumed valid (a known ref, a price in the window and on the
 *   tick, a free slot).
 */
#pragma once

#include "book/order_map.hpp"
#include "platform/platform.hpp"

#include <array>
#include <bit>
#include <cstddef>
#include <cstdint>
#include <span>

namespace mm::book
{
enum class Side : std::uint32_t
{
    Buy  = 0,
    Sell = 1,
};

// defualt's when there is no level, and the max 
inline constexpr std::uint32_t NO_LEVEL   = 0xFFFFFFFF;
inline constexpr std::uint32_t MAX_WINDOW = std::uint32_t{1} << 31;

struct OrderRecordEntry
{
    std::uint32_t remaining : 31;
    Side          side : 1;
    std::uint32_t price;
    std::uint32_t prev;
    std::uint32_t next;
};

static_assert(sizeof(OrderRecordEntry) == 16, "8 orders per 128 B cache line");

// head & tail represnt the first and last in line for the level.
struct Level
{
    std::uint32_t qty;
    std::uint32_t count;
    std::uint32_t head;
    std::uint32_t tail;
};

static_assert(sizeof(Level) == 16, "8 levels per 128 B cache line");

// only used at startup
struct StockConfig
{
    std::uint16_t locate;
    std::uint32_t close_price;
    std::uint32_t tick;
    std::uint32_t levels;
    std::uint32_t max_orders;
};

struct NewOrder
{
    std::uint64_t ref;
    std::uint32_t shares;
    std::uint32_t price;
    Side          side;
};

struct ReplaceOrder
{
    std::uint64_t old_ref;
    std::uint64_t new_ref;
    std::uint32_t shares;
    std::uint32_t price;
};

// TODO(#47): return BookUpdate from add / reduce / remove / replace, so the hot loop reruns the
// strategy only for books whose top (best price, or the qty / count there) changed.
// struct BookUpdate
// {
//     bool top_changed;
// };

// TODO(#52): once the strategy needs them, add reads past the top of book: depth (2nd, 3rd, ... best
// levels), the size of the first order in line, and our own queue position (needs order entry).
// return for best bid/ask.
struct BestLevel
{
    std::uint32_t price;
    std::uint32_t qty;
    std::uint32_t count;
};

// need a class because the value of a "tick" depends on the stock's trading price.
// > $1.00 --> each tick is $0.01
// < $1.00 --> each tick is $0.0001

class PriceToLevel
{
  public:
    explicit PriceToLevel(std::uint32_t tick);
    // fetch price -> level (index) in the ladder.
    [[nodiscard]] std::uint32_t index(std::uint32_t x) const noexcept
    {
        return static_cast<std::uint32_t>((std::uint64_t{x} * m_magic) >> m_shift);
    }
    // simple getter for tick size.
    [[nodiscard]] std::uint32_t tick() const noexcept { return m_tick; }

  private:
//   constant variables that are different dependent on the tick
    std::uint64_t m_magic{0};
    std::uint32_t m_tick{0};
    unsigned      m_shift{0};
};

class alignas(kCacheLine) Book
{
  public:
    [[nodiscard]] static std::size_t book_bytes_required(const StockConfig& stock);

    // contstructor
    Book(std::span<std::byte> memory, const StockConfig& stock);

    // ensure copy semantics don't cause an error..
    Book(const Book&)            = delete;
    Book& operator=(const Book&) = delete;

    void add(const NewOrder& order) noexcept
    {
        // next free slot in m_order_records, which holds orders (including it's place in line @ the level).
        std::uint32_t slot = m_next_free_record_slot;
        // add in the ref_to_slot map that the order ref lives in this slot #.
        // storing it in the ordermap.
        if (!m_order_map.insert(order.ref, slot)) [[unlikely]]
        {
            return;
        }

        // parse side (from enum), ladder idx (from price), bool if it's better than the current ask/bid.
        // we need to know if it's better to cache it in m_best_level (for fast access).
        std::size_t   side         = side_index(order.side);
        std::uint32_t index        = level_index(order.price);
        bool          becomes_best = at_or_better_than_best(side, index);

        // take the next free slot (m_next_free_record_slot) to add the order in m_order_records.
        take_free_record_slot(slot, order);
        // grab level for that side (using index that we have)
        Level& level = m_levels[side][index];
        // add to the level (we add it to the TAIL, because it has the LEAST time priority).
        append_to_level(level, slot);

        // if this was the first order we added to the level, flip to to 1 in our bitmap

        // the bitmap contains whether or not a price level contains an order or not. so like:
        // $9.90 : 1
        // $9.91 : 0
        // $9.92 : 0
        // $9.93 : 1
        // $9.94 : 1

        if (level.count == 1)
        {
            mark_nonempty(side, index);
        }
        // if it became the new best ask or best bid, we can cache it in m_best_level for quick access.
        if (becomes_best)
        {
            m_best_level[side] = index;
        }
    }

    void reduce(std::uint64_t ref, std::uint32_t shares) noexcept
    {
        // find the ref & slot in ordermap
        OrderMapEntry*    found = m_order_map.find(ref);
        std::uint32_t     slot  = (*found).record_slot;
        // fetch order from the order records
        OrderRecordEntry& order = m_order_records[slot];

        // .erase and remove_order_at get side & index.
        if (shares >= order.remaining)
        {
            m_order_map.erase(found);
            remove_order_at(slot);
            return;
        }
        // partial removal, reduce in the order records and price level.
        std::size_t   side  = side_index(order.side);
        std::uint32_t index = level_index(order.price);
        order.remaining     = order.remaining - shares;
        m_levels[side][index].qty -= shares;
    }

    // find {ref, slot} in ordermap, then erase it from the order 
    void remove(std::uint64_t ref) noexcept
    {
        OrderMapEntry* found = m_order_map.find(ref);
        std::uint32_t  slot  = (*found).record_slot;
        // remove from ordermap {ref,slot}
        m_order_map.erase(found);
        // remove from order records & order ladder.
        remove_order_at(slot);
    }

    // 1) find {ref, slot} in ordermap, parse side from order record, erase the old ref from the map
    // 2) add the new order to all three data structures (map, record, level)
    // 3) remove the old order from (record + levels)
    void replace(const ReplaceOrder& order) noexcept
    {
        OrderMapEntry* found = m_order_map.find(order.old_ref);
        std::uint32_t  slot  = (*found).record_slot;
        Side           side  = m_order_records[slot].side;
        m_order_map.erase(found);
        add({.ref = order.new_ref, .shares = order.shares, .price = order.price, .side = side});
        remove_order_at(slot);
    }

    // getter for best_bid/ask. first it resolves the index in the array "m_best_level"
    // then it gets the best level, and returns it (price, qty, count)
    // for now this is only the TOP LEVEL PRICE. in reality we would need more informaiton in the level.
    [[nodiscard]] BestLevel best_bid() const noexcept { return best(side_index(Side::Buy)); }
    [[nodiscard]] BestLevel best_ask() const noexcept { return best(side_index(Side::Sell)); }

    // pointer to "level" struct which holds (qty, price) as well as the (head, tail)
    // head is the first in line to be executed, tail is the last.
    [[nodiscard]] const Level& level(Side side, std::uint32_t index) const noexcept
    {
        return m_levels[side_index(side)][index];
    }

    // pointer to {ref, slot} in the order map.
    // the slot can be used to search up the order record (it's the index).
    [[nodiscard]] const OrderRecordEntry* order(std::uint64_t ref) const noexcept
    {
        // first find the order in the ordermap (stoed as {ref, slot}) as a pointer.
        // if we've found it (found is not a nullptr):
        // dereference the pointer for it's .record_slot attribute, which is teh INDEX in m_order_records.
        // and we want to return a POINTER to the index of the order in the order records (m_order_records).
        const OrderMapEntry* found = m_order_map.find(ref);
        if (found != nullptr)
        {
            return &record((*found).record_slot);
        }
        return nullptr;
    }

    // helper functions for total order count & order RECORD, given we ALREADY have the slot.
    [[nodiscard]] const OrderRecordEntry& record(std::uint32_t slot) const noexcept { return m_order_records[slot]; }
    [[nodiscard]] std::size_t       order_count() const noexcept { return m_order_map.size(); }

  private:
    struct Layout;
    [[nodiscard]] static Layout layout_of(const StockConfig& stock);
    Book(std::span<std::byte> memory, const StockConfig& stock, const Layout& layout);

    [[nodiscard]] static std::size_t side_index(Side side) noexcept { return static_cast<std::size_t>(side); } // 0 or 1

    // returning where a price is in the ladder (the index of it)
    [[nodiscard]] std::uint32_t level_index(std::uint32_t price) const noexcept
    {
        return m_price_to_level.index(price - m_level_zero_price);
    }

    // converting a ladder index to the ITCH price it represents.
    [[nodiscard]] std::uint32_t level_price(std::uint32_t index) const noexcept
    {
        // .tick represents for this stock, how much price each tick represents. ($0.01 or $0.0001).
        return m_level_zero_price + index * m_price_to_level.tick();
    }

    // for a side, given an index in the latter, this is a helper that checks, is the price at this index
    // at, or better than the best bid/ask?
    [[nodiscard]] bool at_or_better_than_best(std::size_t side, std::uint32_t index) const noexcept
    {
        // get the current best level
        std::uint32_t best = m_best_level[side];
        if (best == NO_LEVEL)
        {
            return true;
        }
        if (side == side_index(Side::Buy))
        {
            return index >= best;
        }
        return index <= best;
    }

    // given an order that we want to add, add it to the next free slot.
    // free slots are represented by a linked list. when a slot is denoted as reusable (order removal),
    // it goes to the front of this linked list.
    
    // this is fine to move around because the ref -> slot is only in the order map, where we use linear probing. from there.
    // where it's stored in the RAM (what the slot represents) doesn't really matter.
    void take_free_record_slot(std::uint32_t slot, const NewOrder& order) noexcept
    {
        m_next_free_record_slot = m_order_records[slot].next;
        m_order_records[slot]   = OrderRecordEntry{
            .remaining = order.shares, .side = order.side, .price = order.price, .prev = NO_SLOT, .next = NO_SLOT};
    }

    // when we've added a new order, we need to add it to the level it belongs to.

    // given the slot that it belongs to, first we get the order (from our records)
    // then we add it to the tail (Doubly Linked List style!)

    // 
    void append_to_level(Level& level, std::uint32_t slot) noexcept
    {
        OrderRecordEntry& order = m_order_records[slot];
        order.prev              = level.tail;
        // normal linked list logic, if it's empty, add it and make it the head. otherwise add it to the linked list (the slot #).
        if (level.tail == NO_SLOT)
        {
            level.head = slot;
        }
        else
        {
            m_order_records[level.tail].next = slot;
        }
        // move the tail to the slot (since it goes in with least-priority in the level), increase level attributes (qty, count).
        level.tail = slot;
        level.qty += order.remaining;
        ++level.count;
    }

    // take an order out of its level's line, and fix the links on both sides of it.
    // from a 2D perspective, the head is on the left:
    // head <--> node <--> node <--> node <--> tail. ==> so .prev moves toward the head.
    void unlink_from_level(Level& level, const OrderRecordEntry& order) noexcept
    {
        // left side: if the order was the head, the one behind it becomes the new head.
        // otherwise, the one ahead of it now points (.next) past it.
        if (order.prev == NO_SLOT)
        {
            level.head = order.next;
        }
        else
        {
            m_order_records[order.prev].next = order.next;
        }
        // right side: if the order was the tail, the one ahead of it becomes the new tail.
        // otherwise, the one behind it now points (.prev) past it.
        if (order.next == NO_SLOT)
        {
            level.tail = order.prev;
        }
        else
        {
            m_order_records[order.next].prev = order.prev;
        }
        // update level attributes.
        level.qty -= order.remaining;
        --level.count;
    }

    void remove_order_at(std::uint32_t slot) noexcept
    {
        // retrieve order, it's side, and the ladder index for the price.
        OrderRecordEntry& order    = m_order_records[slot];
        std::size_t       side     = side_index(order.side); // needed for compilation (can't use order.side directly lol). good for readability too i guess.
        std::uint32_t     index    = level_index(order.price);
        // if the level of this order was the best level at this price then we know it was_best.
        bool              was_best = index == m_best_level[side];
        // getting reference from the level.
        Level&            level    = m_levels[side][index];
        // doubly linked list removal (like in LRU cache)
        unlink_from_level(level, order);
        // if the level is now empty, mark it as empty, if it was the best level and it's now empty, we need to update the new best ask/bid.
        if (level.count == 0)
        {
            mark_empty(side, index);
            if (was_best)
            {
                if (side == side_index(Side::Buy))
                {
                    m_best_level[side] = highest_nonempty_at_or_below(side, index);
                }
                else
                {
                    m_best_level[side] = lowest_nonempty_at_or_above(side, index);
                }
            }
        }
        // make order.next equal to the current next free slot (the head of it's linked list)
        order.next              = m_next_free_record_slot;
        // then, our next free record slot reference is our CURRENT slot (which is now linked to all the other free ones!).
        m_next_free_record_slot = slot;
    }

    // side a side and the index (representing a level), we mark it as empty or not in a bit array.
    // bids:   $9.95  $9.96  $9.97  $9.98  $9.99  $10.00
    // bit:      1      0      0      1      0      1
    void mark_nonempty(std::size_t side, std::uint32_t index) noexcept
    {
        m_nonempty_levels[side][index >> 6] |= std::uint64_t{1} << (index & 63);
    }

    void mark_empty(std::size_t side, std::uint32_t index) noexcept
    {
        m_nonempty_levels[side][index >> 6] &= ~(std::uint64_t{1} << (index & 63));
    }

    // finding the next best bid (higest someone is willing to pay). 'from' is the old best.
    // only called from remove_order_at, when the best bid level just emptied (its bit is already 0).
    //
    // the bitmap is an array of uint64 "words". each word = 64 levels, 1 bit each (1 = has orders):
    //   word 0 = levels 0-63, word 1 = levels 64-127, ...   level L lives in word L / 64, bit L % 64.
    //
    // the search: a linear search, but 64 levels at a time instead of 1.
    //   1) start at the word holding 'from', keep only the bits at or below 'from'.
    //   2) if that word is 0, all 64 levels in it are empty -> step DOWN one word, repeat.
    //   3) first non-zero word: countl_zero finds its highest 1 bit in one instruction (no loop).
    //   e.g. from = 100, bids at 98 and 50: word 1 has bit 34 (= level 98) set -> return 98.
    [[nodiscard]] std::uint32_t highest_nonempty_at_or_below(std::size_t side, std::uint32_t from) const noexcept
    {
        // so we get a reference to the empty or not bitarray (this side's bitmap).
        const std::uint64_t* bits = m_nonempty_levels[side];
        // which word holds 'from' (from >> 6 = from / 64).
        std::uint32_t        word = from >> 6;
        // that word, with every bit ABOVE 'from' zeroed out (those are higher prices, not candidates).
        //   ~0 = all 64 bits on. shifting right by (63 - bit of 'from') leaves 1s only at bits 0..from.
        std::uint64_t        mask = bits[word] & (~std::uint64_t{0} >> (63 - (from & 63)));
        // mask == 0 -> these 64 levels are all empty, move one word down (lower prices).
        // ran out of words below -> no bids left on this side.
        while (mask == 0)
        {
            if (word == 0)
            {
                return NO_LEVEL;
            }
            mask = bits[--word];
        }
        // countl_zero = how many 0s before the first 1, counting down from bit 63 (one CPU instruction).
        // so the highest 1 is at bit 63 - countl_zero. add the word's first level (word * 64).
        return (word << 6) + 63 - static_cast<std::uint32_t>(std::countl_zero(mask));
    }

    // the mirror image, for the next best ask (lowest someone is willing to sell at).
    // same search, but: keep bits at or ABOVE 'from', step UP a word at a time,
    // and countr_zero (0s counted up from bit 0) finds the LOWEST 1 bit.
    [[nodiscard]] std::uint32_t lowest_nonempty_at_or_above(std::size_t side, std::uint32_t from) const noexcept
    {
        const std::uint64_t* bits = m_nonempty_levels[side];
        std::uint32_t        word = from >> 6;
        // that word, with every bit BELOW 'from' zeroed out (shift ~0 left so 1s start at 'from').
        std::uint64_t        mask = bits[word] & (~std::uint64_t{0} << (from & 63));
        // empty word -> move one word up (higher prices). past the last word -> no asks left.
        while (mask == 0)
        {
            if (++word == m_bitmap_words)
            {
                return NO_LEVEL;
            }
            mask = bits[word];
        }
        // the lowest 1 is at bit countr_zero. add the word's first level (word * 64).
        return (word << 6) + static_cast<std::uint32_t>(std::countr_zero(mask));
    }

    // helper to get the best level metadata.
    [[nodiscard]] BestLevel best(std::size_t side) const noexcept
    {
        std::uint32_t index = m_best_level[side];
        if (index == NO_LEVEL)
        {
            return {};
        }
        const Level& level = m_levels[side][index];
        return {.price = level_price(index), .qty = level.qty, .count = level.count};
    }

    OrderMap                      m_order_map;  // map of all {ref, slot} for orders.
    OrderRecordEntry*             m_order_records{nullptr}; // ptr to start of map of order records (actual data of all orders).
    std::array<Level*, 2>         m_levels{}; // m_levels[0] and m_levels[1] are pointers to the start of the buy/sell ladders respectively.
    std::array<std::uint64_t*, 2> m_nonempty_levels{}; // same as above, bitarray marking empty/nonempty levels;
    std::array<std::uint32_t, 2>  m_best_level{NO_LEVEL, NO_LEVEL}; // best level cache for bid and ask respectively (in [0] & [1])
    std::uint32_t                 m_next_free_record_slot{NO_SLOT}; // head of linked list storing free slot indicies.
    std::uint32_t                 m_level_zero_price{0}; // constant denoting the price at the FIRST index of our array. this tells us the price range we support!
    std::uint32_t                 m_bitmap_words{0}; // # of "words" in bitmap. (word = 64 bits).
    PriceToLevel                  m_price_to_level; // helper class that conversts prices to the level they belong to. must be unique per class!
};
} // namespace mm::book

// ==========================================================================================
// ALTERNATIVE DESIGN: one flat orders[ref] array shared by every book. The ITCH ref is the
// slot: one load per lookup, no hash, no free list.
//
// NOT CHOSEN BECAUSE:
//   - the ITCH spec only promises refs are unique for the day. Its 2009-02-03 revision removed
//     "increasing, but not necessarily sequential", so refs may be sparse or out of order.
//   - the array is sized to the whole market's highest ref (GBs), not to our stocks' live
//     orders, so resting orders sit spread over cold memory instead of a small pool.
//   - resetting one stock for recovery means walking the whole array.
// ==========================================================================================

// TODO(#50): restore what the minimal book cut: bad-input checks + counters, the overflow store,
// clear() / crossed() / extra reads, and the two-level bitmap.

// ==========================================================================================
// HOW THE BITMAP ("WORD LOGIC") FINDS THE NEXT BEST PRICE
//
// the job: when the best bid empties, find the next highest price that still has orders.
//
// 1) one light per price. m_nonempty_levels[side] has 1 bit per level: on = has orders.
//      level:  50 ... 97  98  99  100
//      light:  on ... off on  off off      <- 100 just emptied
//    checking light by light works, but a gap of 1,000 dark lights = 1,000 checks.
//
// 2) panels of 64. a std::uint64_t is 64 bits, so one number holds 64 lights: that's a "word".
//      word 0 = levels 0-63, word 1 = levels 64-127, ...
//      level L -> word L / 64 (L >> 6), bit L % 64 (L & 63).      level 98 = word 1, bit 34.
//    m_bitmap_words = levels / 64 = how many words each side has.
//
// 3) check a whole word at once. "is this number 0?" = are all 64 lights off? one check.
//      a) start at the word holding the old best, ignore the lights above it (higher prices).
//      b) word == 0 -> all 64 off -> step down one word. no words left -> NO_LEVEL (no bids).
//      c) first word with a light on: which light? NO loop over the 64. countl_zero is one CPU
//         instruction (clz on ARM, lzcnt on x86, ~1-3 cycles): a circuit looks at all 64 bits
//         at the same time and returns how many 0s sit above the highest 1.
//      d) highest light = bit 63 - countl_zero. level = word * 64 + that bit.
//
//    e.g. old best = 100, bids at 98 and 50:
//      word 1, lights above 100 ignored -> bit 34 is on -> countl_zero = 29 -> bit 63 - 29 = 34
//      -> level 64 + 34 = 98.
//      if 98 were empty: word 1 = 0 -> step to word 0 -> bit 50 on -> level 50 (1 extra step to
//      skip 50 empty prices).
//
// asks = mirror image: step UP, ignore lights below, countr_zero (0s counted from bit 0) gives
// the LOWEST light, and stop at m_bitmap_words.
//
// it's a linear search over words, not SIMD: a normal 64-bit register, 64 flags packed in it.
// gotcha: no upper bound on steps. a nearly empty side can walk every word (p99 risk) until the
// two-level bitmap (a small bitmap of which words are non-zero) comes back with #50.
// ==========================================================================================
