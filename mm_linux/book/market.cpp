/*
 * book/market: Market construction (startup only).
 *
 *   Market(allocator, stocks)
 *        |
 *        +-- stocks.size() >= NOT_TRADED ................. throw invalid_argument
 *        +-- allocate_memory(128 KB) for the locate table, every entry = NOT_TRADED
 *        +-- allocate_memory(N x sizeof(OrderMap), rounded up to whole cache lines) for the maps
 *        +-- for each stock i:
 *               locate already listed .................... throw invalid_argument
 *               allocate_memory(bytes_required(capacity)) for its entries,
 *               construct_at(maps + i, ...), locate -> i
 *
 * OrderMap is trivially destructible (it only points into the hugepage), so nothing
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
static_assert(std::is_trivially_destructible_v<OrderMap>, "Market never calls ~OrderMap()");

Market::Market(memory::HugepageAllocator& allocator, std::span<const StockConfig> stocks)
{
    if (stocks.size() >= NOT_TRADED)
    {
        throw std::invalid_argument("too many stocks for a uint16 locate table");
    }

    std::span<std::byte> table = allocator.allocate_memory(LOCATES * sizeof(std::uint16_t));
    std::uint16_t*       first = reinterpret_cast<std::uint16_t*>(table.data());
    for (std::size_t i = 0; i < LOCATES; ++i)
    {
        std::construct_at(first + i, NOT_TRADED);
    }
    m_locate_to_index = {first, LOCATES};

    std::size_t maps_bytes = (stocks.size() * sizeof(OrderMap) + kCacheLine - 1) & ~(kCacheLine - 1);
    OrderMap*   maps       = reinterpret_cast<OrderMap*>(allocator.allocate_memory(maps_bytes).data());
    for (std::size_t i = 0; i < stocks.size(); ++i)
    {
        const StockConfig& stock = stocks[i];
        if (m_locate_to_index[stock.locate] != NOT_TRADED)
        {
            throw std::invalid_argument("locate " + std::to_string(stock.locate) + " is listed twice");
        }
        std::construct_at(maps + i, allocator.allocate_memory(OrderMap::bytes_required(stock.order_capacity)),
                          stock.order_capacity);
        m_locate_to_index[stock.locate] = static_cast<std::uint16_t>(i);
    }
    m_order_maps = {maps, stocks.size()};
}
} // namespace mm::book
