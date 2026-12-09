/*
 * book/order_map: OrderMap layout.
 *
 *   OrderMap(memory, capacity)
 *        |
 *        +-- capacity < 2 or not a power of two ...... throw invalid_argument
 *        +-- memory not kCacheLine-aligned ........... throw invalid_argument
 *        +-- memory smaller than bytes_required ...... throw invalid_argument
 *        |
 *        +-- construct every slot as OrderEntry{} (occupied = 0)
 */
#include "book/order_map.hpp"

#include "platform/platform.hpp"

#include <bit>
#include <memory>
#include <stdexcept>

namespace mm::book
{
std::size_t OrderMap::bytes_required(std::size_t capacity) noexcept
{
    return capacity * sizeof(OrderEntry);
}

OrderMap::OrderMap(std::span<std::byte> memory, std::size_t capacity)
    // see .hpp file for intiialization and usage for these.
    : m_capacity{capacity},
      m_mask{capacity - 1},
      m_shift{64u - static_cast<unsigned>(std::countr_zero(capacity))}
{
    // attempt to initialize with a capacity too low
    if (capacity < 2 || !std::has_single_bit(capacity))
    {
        throw std::invalid_argument("order map capacity must be a power of two >= 2");
    }
    // attempt to initialize with a non cache alignable size
    if (reinterpret_cast<std::uintptr_t>(memory.data()) % kCacheLine != 0)
    {
        throw std::invalid_argument("order map memory must start on a cache line");
    }
    // not enough memory remaining
    if (memory.size() < bytes_required(capacity))
    {
        throw std::invalid_argument("order map memory is smaller than bytes_required()");
    }

    // getting a pointer to the start of our memory, declaring it to a pointer of type "OrderEntry",
    // then for the entire capacity, we fill it with EMPTY "OrderEntry" structs. (completely empty).
    m_entry_map = reinterpret_cast<OrderEntry*>(memory.data());
    for (std::size_t i = 0; i < capacity; ++i)
    {
        std::construct_at(m_entry_map + i);
    }
}
} // namespace mm::book
