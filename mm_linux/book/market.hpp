/*
 * book/market: every traded stock's Book and the locate -> book lookup.
 *
 * ITCH tags every message with a 2-byte stock locate. Market turns it into that
 * stock's Book. Most messages are for stocks we don't trade, so book() first checks
 * a small bitmap (one bit per locate) and skips them there, before touching the
 * big table or any book.
 *
 *   m_traded_locates   [ 1,024 x uint64 ]   8 KB, bit = 1 if we trade that locate
 *        locate L  ->  word L >> 6, bit L & 63      e.g. 4242 -> word 66, bit 18
 *        bit 0 -> nullptr (skip)                    stays in L1: the only memory most messages touch
 *        bit 1 -> v
 *   m_locate_to_index  [ 65,536 x uint16 ]  128 KB, carved from the hugepage; only our entries are read
 *        locate 7  -> 0 ----+
 *        locate 9  -> 1 ----|-----+
 *        locate 12 -> 2 ----|-----|-----+
 *        others    -> NOT_TRADED  |     |
 *                           v     v     v
 *   m_books            [ book 0 | book 1 | book 2 ]   the Book objects, carved from the hugepage:
 *                                                      a fixed array, built once, nothing can grow it
 *                        each book's order map, order pool, levels and bitmaps are carved
 *                        from the hugepage too, sized per stock (Book::book_bytes_required(stock))
 *
 *   StockConfig { locate, close_price, tick, levels, max_orders }: one per traded stock.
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
inline constexpr std::uint16_t NOT_TRADED          = 0xFFFF;
inline constexpr std::size_t   LOCATES             = 65536;
inline constexpr std::size_t   TRADED_BITMAP_WORDS = LOCATES / 64;

// this just maps {plain int : stock locate}
class Market
{
  public:

    // allocate memory for this config
    Market(memory::HugepageAllocator& allocator, std::span<const StockConfig> stocks);

    // ensure copy is not allowed (needed for compiling)
    Market(const Market&)            = delete;
    Market& operator=(const Market&) = delete;

    // find the book from a due locate. if it's not traded, return nullptr
    [[nodiscard]] Book* book(std::uint16_t locate) noexcept
    {
        // right shift 6 bits, tells us which WORD out of the bitmap this locate is in.
        std::uint64_t word = m_traded_locates[locate >> 6];
        // which bit IN THE WORD represents this locate. is it empty / not traded?
        if (((word >> (locate & 63)) & 1) == 0)
        {
            return nullptr;
        }
        return &m_books[m_locate_to_index[locate]];
    }

    // list of books (the Book objects live in the hugepage)
    [[nodiscard]] std::span<const Book> books() const noexcept { return m_books; }

  private:
        // spans over the traded bitmap, locate table and books, all carved from the hugepage
    std::span<std::uint64_t> m_traded_locates;
    std::span<std::uint16_t> m_locate_to_index;
    std::span<Book>          m_books;
};
} // namespace mm::book
