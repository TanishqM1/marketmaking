/*
 * book/market: Market construction (startup only).
 *
 *   Market(allocator, stocks)
 *        |
 *        +-- stocks.size() >= NOT_TRADED ................. throw invalid_argument
 *        +-- allocate_memory(8 KB) for the traded bitmap, every bit = 0
 *        +-- allocate_memory(128 KB) for the locate table, every entry = NOT_TRADED
 *        +-- allocate_memory(N x sizeof(Book)) for the books (Book is cache-line aligned)
 *        +-- for each stock i:
 *               locate already listed .................... throw invalid_argument
 *               allocate_memory(book_bytes_required(stock)) for its order map, pool, levels
 *               and bitmaps; construct_at(books + i, ...), locate -> i, set the locate's bit
 *
 * Book is trivially destructible (it only points into the hugepage), so nothing
 * needs destroying: the memory goes away with HugePageRegion.
 */
#include "book/market.hpp"

#include "platform/platform.hpp"

#include <memory>
#include <stdexcept>
#include <string>
#include <type_traits>

namespace mm::book
{
static_assert(std::is_trivially_destructible_v<Book>, "Market never calls ~Book()");
static_assert(sizeof(Book) % kCacheLine == 0, "books sit back to back on whole cache lines");

Market::Market(memory::HugepageAllocator& allocator, std::span<const StockConfig> stocks)
{
    if (stocks.size() >= NOT_TRADED)
    {
        throw std::invalid_argument("too many stocks for a uint16 locate table");
    }

    std::span<std::byte> bitmap = allocator.allocate_memory(TRADED_BITMAP_WORDS * sizeof(std::uint64_t));
    std::uint64_t*       words  = reinterpret_cast<std::uint64_t*>(bitmap.data());
    for (std::size_t i = 0; i < TRADED_BITMAP_WORDS; ++i)
    {
        std::construct_at(words + i, std::uint64_t{0});
    }
    m_traded_locates = {words, TRADED_BITMAP_WORDS};

    std::span<std::byte> table = allocator.allocate_memory(LOCATES * sizeof(std::uint16_t));
    std::uint16_t*       first = reinterpret_cast<std::uint16_t*>(table.data());
    for (std::size_t i = 0; i < LOCATES; ++i)
    {
        std::construct_at(first + i, NOT_TRADED);
    }
    m_locate_to_index = {first, LOCATES};

    Book* books = reinterpret_cast<Book*>(allocator.allocate_memory(stocks.size() * sizeof(Book)).data());
    for (std::size_t i = 0; i < stocks.size(); ++i)
    {
        const StockConfig& stock = stocks[i];
        if (m_locate_to_index[stock.locate] != NOT_TRADED)
        {
            throw std::invalid_argument("locate " + std::to_string(stock.locate) + " is listed twice");
        }
        std::construct_at(books + i, allocator.allocate_memory(Book::book_bytes_required(stock)), stock);
        m_locate_to_index[stock.locate] = static_cast<std::uint16_t>(i);
        // ">> 6" is shift right 6 bytes. |11001000| becomes |00000011|
        // this tells us which of the 1024 words belongs to THIS locate.

        // "& 63" is bitwise AND with 63.
        // this tells us which of the words 64 bit is THIS locate.
        
        // this line marks on STARTUP a stock that IS TRADED as "1" in the stock bitmap.
        std::size_t   word_index  = stock.locate / 64;
        std::size_t   bit_in_word = stock.locate % 64;
        std::uint64_t traded_bit  = std::uint64_t{1} << bit_in_word;
        m_traded_locates[word_index] = m_traded_locates[word_index] | traded_bit;
    }
    m_books = {books, stocks.size()};
}
} // namespace mm::book
