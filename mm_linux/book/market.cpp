/*
 * book/market: Market construction (startup only).
 *
 *   Market(allocator, stocks, max_order_ref)
 *        |
 *        +-- stocks.size() >= NOT_TRADED ................. throw invalid_argument
 *        +-- max_order_ref 0 or > 2^32 - 1 ............... throw invalid_argument
 *        +-- max_order_ref * 16 B not whole cache lines .. throw invalid_argument
 *        +-- allocate_memory(128 KB) for the locate table, every entry = NOT_TRADED
 *        +-- allocate_memory(max_order_ref x 16 B) for orders[], every slot = OrderEntry{}
 *        +-- allocate_memory(N x sizeof(Book)) for the books (Book is cache-line aligned)
 *        +-- for each stock i:
 *               locate already listed .................... throw invalid_argument
 *               allocate_memory(bytes_required(levels)) for its levels + bitmaps,
 *               construct_at(books + i, ...), locate -> i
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

Market::Market(memory::HugepageAllocator& allocator, std::span<const StockConfig> stocks, std::size_t max_order_ref)
{
    if (stocks.size() >= NOT_TRADED)
    {
        throw std::invalid_argument("too many stocks for a uint16 locate table");
    }
    if (max_order_ref == 0 || max_order_ref > NO_ORDER)
    {
        throw std::invalid_argument("max_order_ref must be 1 .. 2^32 - 1");
    }
    if ((max_order_ref * sizeof(OrderEntry)) % kCacheLine != 0)
    {
        throw std::invalid_argument("max_order_ref * 16 B must be whole cache lines");
    }

    std::span<std::byte> table = allocator.allocate_memory(LOCATES * sizeof(std::uint16_t));
    std::uint16_t*       first = reinterpret_cast<std::uint16_t*>(table.data());
    for (std::size_t i = 0; i < LOCATES; ++i)
    {
        std::construct_at(first + i, NOT_TRADED);
    }
    m_locate_to_index = {first, LOCATES};

    OrderEntry* orders = reinterpret_cast<OrderEntry*>(allocator.allocate_memory(max_order_ref * sizeof(OrderEntry)).data());
    for (std::size_t i = 0; i < max_order_ref; ++i)
    {
        std::construct_at(orders + i);
    }
    m_orders = {orders, max_order_ref};

    Book* books = reinterpret_cast<Book*>(allocator.allocate_memory(stocks.size() * sizeof(Book)).data());
    for (std::size_t i = 0; i < stocks.size(); ++i)
    {
        const StockConfig& stock = stocks[i];
        if (m_locate_to_index[stock.locate] != NOT_TRADED)
        {
            throw std::invalid_argument("locate " + std::to_string(stock.locate) + " is listed twice");
        }
        std::construct_at(books + i, allocator.allocate_memory(Book::bytes_required(stock.levels)), m_orders, stock);
        m_locate_to_index[stock.locate] = static_cast<std::uint16_t>(i);
    }
    m_books = {books, stocks.size()};
}
} // namespace mm::book
