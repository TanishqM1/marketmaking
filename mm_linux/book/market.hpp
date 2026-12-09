/*
 * book/market: every traded stock's order map, and the locate -> map lookup.
 *
 * ITCH tags every message with a 2-byte stock locate. Market turns it into that
 * stock's OrderMap with one table load. Stocks we don't trade map to NOT_TRADED,
 * so their messages are skipped before touching any map.
 *
 *   m_locate_to_index  [ 65,536 x uint16 ]  128 KB, carved from the hugepage
 *        locate 7  -> 0 ----+
 *        locate 9  -> 1 ----|-----+
 *        locate 12 -> 2 ----|-----|-----+
 *        others    -> NOT_TRADED  |     |
 *                           v     v     v
 *   m_order_maps       [ map 0 | map 1 | map 2 ]   the OrderMap objects, carved from the hugepage:
 *                                                   a fixed array, built once, nothing can grow it
 *                        each map's entries carved from the hugepage too, sized per stock
 *
 *   StockConfig { locate, order_capacity }: one per traded stock, read at startup.
 *
 * Everything is built in the constructor at startup; order_map() is the hot-path call.
 */
#pragma once

#include "book/order_map.hpp"
#include "memory/memory.hpp"

#include <cstddef>
#include <cstdint>
#include <span>

namespace mm::book
{
    // initializer for stock that is NOT traded. and scale for locates
inline constexpr std::uint16_t NOT_TRADED = 0xFFFF;
inline constexpr std::size_t   LOCATES    = 65536;

struct StockConfig
{
    std::uint16_t locate;
    std::size_t   order_capacity;
};

// this just maps {plain int : stock locate}
class Market
{
  public:

    // allocate memory for this config
    Market(memory::HugepageAllocator& allocator, std::span<const StockConfig> stocks);

    // ensure copy is not allowed (needed for compiling)
    Market(const Market&)            = delete;
    Market& operator=(const Market&) = delete;

    // find the ordermap from a due locate. if it's not traded, return nullptr
    [[nodiscard]] OrderMap* order_map(std::uint16_t locate) noexcept
    {
        std::uint16_t index = m_locate_to_index[locate];
        if (index == NOT_TRADED)
        {
            return nullptr;
        }
        return &m_order_maps[index];
    }

    // list of ordermaps (the OrderMap objects live in the hugepage)
    [[nodiscard]] std::span<const OrderMap> order_maps() const noexcept { return m_order_maps; }

  private:
        // list of ordermaps stored in std::vector
    std::span<std::uint16_t> m_locate_to_index;
    std::span<OrderMap>      m_order_maps;
};
} // namespace mm::book
