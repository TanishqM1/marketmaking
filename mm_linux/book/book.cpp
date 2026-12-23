/*
 * book/book: PriceToLevel and Book setup (startup only).
 *
 *   PriceToLevel(tick)
 *        tick == 0 or tick >= 2^31 ......................... throw invalid_argument
 *        shift = 32 + bit_width(tick), magic = ceil(2^shift / tick)
 *
 *   layout_of(stock): checks the config once and sizes every piece, each rounded up to whole cache lines:
 *        [ order_map | order_records | bid levels | ask levels | bid nonempty_levels | ask nonempty_levels ]
 *        levels == 0 or not a multiple of 64 ............... throw invalid_argument
 *        max_orders == 0 or >= 2^32 - 2 .................... throw invalid_argument
 *        tick == 0 ......................................... throw invalid_argument
 *        levels * tick >= 2^31 ............................. throw invalid_argument
 *        window runs past the largest uint32 price ......... throw invalid_argument
 *        order_records = max_orders + 1 (the spare slot U adds into before it removes)
 *        order_map capacity = power of two >= 2 * max_orders (load <= 0.5)
 *   book_bytes_required(stock) = layout_of(stock).total_bytes
 *
 *   Book(memory, stock) -> Book(memory, stock, layout_of(stock))
 *        +-- memory too small .............................. throw invalid_argument
 *            (memory starts on a cache line: HugepageAllocator guarantees it, so it isn't re-checked)
 *        +-- order_map built in the member initializer list (it has no default constructor)
 *        +-- order slots chained 0 -> 1 -> ... -> NO_SLOT (all free),
 *            every level = { 0, 0, NO_SLOT, NO_SLOT }, every nonempty_levels word = 0
 */
#include "book/book.hpp"

#include <limits>
#include <memory>
#include <stdexcept>

namespace mm::book
{
struct Book::Layout
{
    // number of entries
    std::size_t order_map_entries;
    // all # of bytes bassed on order_map_entries.
    std::size_t order_map_bytes;
    std::size_t order_records_bytes;
    std::size_t levels_bytes;
    std::size_t nonempty_levels_bytes;
    std::size_t total_bytes;
    std::uint32_t level_zero_price;
};

namespace
{
std::span<std::byte> checked_book_memory(std::span<std::byte> memory, std::size_t min_bytes_required)
{
    if (memory.size() < min_bytes_required)
    {
        throw std::invalid_argument("book memory is smaller than book_bytes_required()");
    }
    return memory;
}

// free slots are chained via a singly linked list format: slot 0 -> 1 -> 2 -> ... -> NO_SLOT.
void init_free_record_slots(OrderRecordEntry* order_records, std::uint32_t capacity) noexcept
{
    for (std::uint32_t i = 0; i < capacity; ++i)
    {
        std::construct_at(
            order_records + i,
            OrderRecordEntry{.remaining = 0, .side = Side::Buy, .price = 0, .prev = NO_SLOT, .next = i + 1});
    }
    order_records[capacity - 1].next = NO_SLOT;
}
} // namespace

// for each book, each tick represents a unique price. this is because it depends on the start price of the ladder at index 0.
// so we build a "pricetolevel" class for each one to easily handle this.
PriceToLevel::PriceToLevel(std::uint32_t tick)
    : m_tick{tick}
{
    if (tick == 0 || tick >= MAX_WINDOW)
    {
        throw std::invalid_argument("tick must be 1 .. 2^31 - 1");
    }
    // given an ITCH price, what level does it belong at for the order ?? 
    m_shift = 32u + static_cast<unsigned>(std::bit_width(tick));
    m_magic = ((std::uint64_t{1} << m_shift) + tick - 1) / tick;
}

// helper struct with all of them config-derived attributes for a specific book.
Book::Layout Book::layout_of(const StockConfig& stock)
{
    // startup code
    // TODO(#66): verify & optimize error chaining.
    if (stock.levels == 0 || stock.levels % 64 != 0)
    {
        throw std::invalid_argument("book levels must be a positive multiple of 64");
    }
    if (stock.max_orders == 0 || stock.max_orders >= NO_SLOT - 1)
    {
        throw std::invalid_argument("book max_orders must be 1 .. 2^32 - 3");
    }
    if (stock.tick == 0)
    {
        throw std::invalid_argument("tick must be 1 .. 2^31 - 1");
    }
    std::uint64_t range = std::uint64_t{stock.levels} * stock.tick;
    if (range >= MAX_WINDOW)
    {
        throw std::invalid_argument("book window (levels * tick) must be under 2^31");
    }
    std::uint32_t anchor           = stock.close_price - stock.close_price % stock.tick;
    std::uint64_t half             = std::uint64_t{stock.levels / 2} * stock.tick;
    std::uint32_t level_zero_price = 0;
    if (anchor >= half)
    {
        level_zero_price = static_cast<std::uint32_t>(anchor - half);
    }
    if (std::uint64_t{level_zero_price} + range - 1 > std::numeric_limits<std::uint32_t>::max())
    {
        throw std::invalid_argument("book window runs past the largest price");
    }

    // 1 "word" is 64 bits, representing 64 levels.
    std::size_t words    = stock.levels / 64;
    // returns larger value that we want to be able to store from:
    // smallest value of power-two (that supports at least max orders).
    std::size_t capacity = std::bit_ceil(std::size_t{stock.max_orders} * 2);

    Layout layout{
        .order_map_entries     = capacity,
        .order_map_bytes       = OrderMap::bytes_required(capacity),
        .order_records_bytes   = round_up((std::size_t{stock.max_orders} + 1) * sizeof(OrderRecordEntry), kCacheLine),
        .levels_bytes          = round_up(std::size_t{stock.levels} * sizeof(Level), kCacheLine),
        .nonempty_levels_bytes = round_up(words * sizeof(std::uint64_t), kCacheLine),
        .total_bytes           = 0,
        .level_zero_price      = level_zero_price,
    };
    layout.total_bytes = layout.order_map_bytes + layout.order_records_bytes + 2 * (layout.levels_bytes + layout.nonempty_levels_bytes);
    return layout;
}

// normal bytes required to allocate the entire book.
std::size_t Book::book_bytes_required(const StockConfig& stock)
{
    return layout_of(stock).total_bytes;
}

// book constructor! runtime creation based on conig values.
Book::Book(std::span<std::byte> memory, const StockConfig& stock)
    : Book(memory, stock, layout_of(stock))
{
}

// create the ordermap first (member initializer list), then carve the rest from the memory after it.
Book::Book(std::span<std::byte> memory, const StockConfig& stock, const Layout& layout)
    : m_order_map{checked_book_memory(memory, layout.total_bytes).first(layout.order_map_bytes), layout.order_map_entries},
      m_next_free_record_slot{0},
      m_level_zero_price{layout.level_zero_price},
      m_bitmap_words{stock.levels / 64},
      m_price_to_level{stock.tick}
{
    // get next available memory (ptr to it), right after the ordermap.
    std::byte* next = memory.data() + layout.order_map_bytes;

    // create record map, initialize it with EMPTY entries, and also link free slots (via linked list chaining)
    m_order_records = reinterpret_cast<OrderRecordEntry*>(next);
    init_free_record_slots(m_order_records, stock.max_orders + 1);
    next += layout.order_records_bytes;

    // just goes for 0 & 1 lol
    for (Level*& side_ladder_start : m_levels)
    {
        // for each side, initialize each level
        side_ladder_start = reinterpret_cast<Level*>(next);
        for (std::uint32_t i = 0; i < stock.levels; ++i)
        {
            std::construct_at(side_ladder_start + i, Level{.qty = 0, .count = 0, .head = NO_SLOT, .tail = NO_SLOT});
        }
        next += layout.levels_bytes;
    }
    // for each side's non empty levels bitmap, initialize it to 0.
    for (std::uint64_t*& side_bitmap_start : m_nonempty_levels)
    {
        side_bitmap_start = reinterpret_cast<std::uint64_t*>(next);
        for (std::uint32_t i = 0; i < m_bitmap_words; ++i)
        {
            std::construct_at(side_bitmap_start + i, std::uint64_t{0});
        }
        next += layout.nonempty_levels_bytes;
    }
}
} // namespace mm::book

// TODO(#50): restore what the minimal book cut: bad-input checks + counters, the overflow store,
// clear() / crossed() / extra reads, and the two-level bitmap.
