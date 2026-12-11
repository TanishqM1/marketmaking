/*
 * book/market: every traded stock's Book, the shared orders[ref] array, and the
 * locate -> book lookup.
 *
 * ITCH tags every message with a 2-byte stock locate. Market turns it into that
 * stock's Book with one table load. Stocks we don't trade map to NOT_TRADED,
 * so their messages are skipped before touching any book.
 *
 *   m_locate_to_index  [ 65,536 x uint16 ]  128 KB, carved from the hugepage
 *        locate 7  -> 0 ----+
 *        locate 9  -> 1 ----|-----+
 *        locate 12 -> 2 ----|-----|-----+
 *        others    -> NOT_TRADED  |     |
 *                           v     v     v
 *   m_books            [ book 0 | book 1 | book 2 ]   the Book objects, carved from the hugepage:
 *                                                      a fixed array, built once, nothing can grow it
 *                        each book's levels + bitmaps carved from the hugepage too, sized per stock
 *
 *   m_orders           [ OrderEntry x max_order_ref ]  orders[ref], shared by every book
 *                        (ITCH refs are unique per day across all stocks)
 *
 *   StockConfig { locate, close_price, tick, levels }: one per traded stock, read at startup.
 *
 * Everything is built in the constructor at startup; book() is the hot-path call.
 */
#pragma once

#include "book/book.hpp"
#include "memory/memory.hpp"

#include <cstddef>
#include <cstdint>
#include <span>

namespace mm::book
{
    // initializer for stock that is NOT traded. and scale for locates
inline constexpr std::uint16_t NOT_TRADED = 0xFFFF;
inline constexpr std::size_t   LOCATES    = 65536;

// this just maps {plain int : stock locate}
class Market
{
  public:

    // allocate memory for this config
    Market(memory::HugepageAllocator& allocator, std::span<const StockConfig> stocks, std::size_t max_order_ref);

    // ensure copy is not allowed (needed for compiling)
    Market(const Market&)            = delete;
    Market& operator=(const Market&) = delete;

    // find the ordermap from a due locate. if it's not traded, return nullptr
    [[nodiscard]] Book* book(std::uint16_t locate) noexcept
    {
        std::uint16_t index = m_locate_to_index[locate];
        if (index == NOT_TRADED)
        {
            return nullptr;
        }
        return &m_books[index];
    }

    // list of ordermaps (the OrderMap objects live in the hugepage)
    [[nodiscard]] std::span<const Book>       books() const noexcept { return m_books; }
    [[nodiscard]] std::span<const OrderEntry> orders() const noexcept { return m_orders; }

  private:
        // list of ordermaps stored in std::vector
    std::span<std::uint16_t> m_locate_to_index;
    std::span<Book>          m_books;
    std::span<OrderEntry>    m_orders;
};
} // namespace mm::book
