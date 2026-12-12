/*
 * book/order_map: OrderMap setup and clear (startup / recovery only).
 *
 *   bytes_required(capacity) = capacity * 16, after checking the capacity:
 *        capacity < 2 or not a power of two ............ throw invalid_argument
 *        capacity * 16 overflows ....................... throw invalid_argument
 *        capacity * 16 not whole cache lines ........... throw invalid_argument
 *
 *   OrderMap(memory, capacity)
 *        +-- bytes_required(capacity) checks ........... throw invalid_argument
 *        +-- memory not kCacheLine-aligned ............. throw invalid_argument
 *        +-- memory smaller than bytes_required ........ throw invalid_argument
 *        +-- every entry = { 0, NO_SLOT } (empty)
 *
 *   clear(): every entry back to empty, count = 0.
 */
#include "book/order_map.hpp"

#include "platform/platform.hpp"

#include <bit>
#include <limits>
#include <memory>
#include <stdexcept>

namespace mm::book
{
std::size_t OrderMap::bytes_required(std::size_t capacity)
{
    if (capacity < 2 || !std::has_single_bit(capacity))
    {
        throw std::invalid_argument("order map capacity must be a power of two >= 2");
    }
    if (capacity > std::numeric_limits<std::size_t>::max() / sizeof(OrderMapEntry))
    {
        throw std::invalid_argument("order map capacity is too large");
    }
    if ((capacity * sizeof(OrderMapEntry)) % kCacheLine != 0)
    {
        throw std::invalid_argument("order map capacity * 16 B must be whole cache lines");
    }
    return capacity * sizeof(OrderMapEntry);
}

OrderMap::OrderMap(std::span<std::byte> memory, std::size_t capacity)
    : m_capacity{capacity},
      m_mask{capacity - 1},
      m_shift{64u - static_cast<unsigned>(std::countr_zero(capacity))}
{
    std::size_t bytes = bytes_required(capacity);
    if (reinterpret_cast<std::uintptr_t>(memory.data()) % kCacheLine != 0)
    {
        throw std::invalid_argument("order map memory must start on a cache line");
    }
    if (memory.size() < bytes)
    {
        throw std::invalid_argument("order map memory is smaller than bytes_required()");
    }
    m_entries = reinterpret_cast<OrderMapEntry*>(memory.data());
    for (std::size_t i = 0; i < capacity; ++i)
    {
        std::construct_at(m_entries + i, OrderMapEntry{.ref = 0, .record_slot = NO_SLOT, .pad = 0});
    }
}

void OrderMap::clear() noexcept
{
    for (std::size_t i = 0; i < m_capacity; ++i)
    {
        m_entries[i] = OrderMapEntry{.ref = 0, .record_slot = NO_SLOT, .pad = 0};
    }
    m_count = 0;
}
} // namespace mm::book
