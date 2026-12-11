/*
 * book/order_map_retired.cpp: retired. Not compiled (not in CMakeLists.txt), kept for reference.
 * The live design is book/book.hpp (per-stock L3 Book: book/order_map + an order pool).
 */

// REVIVED as book/order_map (ref -> pool slot): its entries now hold only a pool slot, so
// backward-shift moving them breaks nothing. The order data and FIFO links live in the book's pool.

// ==========================================================================================
// ALTERNATIVE DESIGN: one open-addressing hash map per stock, ref -> {remaining, price, side},
// Fibonacci hash, linear probing, backward-shift delete.
//
// NOT CHOSEN BECAUSE:
//   - the flat orders[ref] array finds an order in one load: no hash, no probe.
//   - backward-shift MOVES entries, which would break the L3 book's prev/next links
//     (fixing that needs a separate pool = one more dependent load on every E/X/D/U).
//   - RAM comes from the config file, so the flat array's size isn't a constraint.
// ==========================================================================================

// /*
//  * book/order_map: OrderMap layout.
//  *
//  *   bytes_required(capacity) = capacity * 16, after checking the capacity:
//  *        capacity < 2 or not a power of two ............ throw invalid_argument
//  *        capacity * 16 overflows ....................... throw invalid_argument
//  *        capacity * 16 not whole cache lines ........... throw invalid_argument
//  *                                                        (min 8 entries on 128 B lines, 4 on 64 B)
//  *
//  *   OrderMap(memory, capacity)
//  *        |
//  *        +-- bytes_required(capacity) checks ........... throw invalid_argument
//  *        +-- memory not kCacheLine-aligned ............. throw invalid_argument
//  *        +-- memory smaller than bytes_required ........ throw invalid_argument
//  *        |
//  *        +-- construct every slot as OrderEntry{} (occupied = 0)
//  */
// #include "book/order_map.hpp"
//
// #include "platform/platform.hpp"
//
// #include <bit>
// #include <limits>
// #include <memory>
// #include <stdexcept>
//
// namespace mm::book
// {
// std::size_t OrderMap::bytes_required(std::size_t capacity)
// {
//     if (capacity < 2 || !std::has_single_bit(capacity))
//     {
//         throw std::invalid_argument("order map capacity must be a power of two >= 2");
//     }
//     if (capacity > std::numeric_limits<std::size_t>::max() / sizeof(OrderEntry))
//     {
//         throw std::invalid_argument("order map capacity is too large");
//     }
//     if ((capacity * sizeof(OrderEntry)) % kCacheLine != 0)
//     {
//         throw std::invalid_argument("order map capacity * 16 B must be whole cache lines");
//     }
//     return capacity * sizeof(OrderEntry);
// }
//
// OrderMap::OrderMap(std::span<std::byte> memory, std::size_t capacity)
//     // see .hpp file for intiialization and usage for these.
//     : m_capacity{capacity},
//       m_mask{capacity - 1},
//       m_shift{64u - static_cast<unsigned>(std::countr_zero(capacity))}
// {
//     // attempt to initialize with a capacity that bytes_required() rejects (it throws).
//     std::size_t bytes = bytes_required(capacity);
//     // attempt to initialize with a non cache alignable size
//     if (reinterpret_cast<std::uintptr_t>(memory.data()) % kCacheLine != 0)
//     {
//         throw std::invalid_argument("order map memory must start on a cache line");
//     }
//     // not enough memory remaining
//     if (memory.size() < bytes)
//     {
//         throw std::invalid_argument("order map memory is smaller than bytes_required()");
//     }
//
//     // getting a pointer to the start of our memory, declaring it to a pointer of type "OrderEntry",
//     // then for the entire capacity, we fill it with EMPTY "OrderEntry" structs. (completely empty).
//     m_entry_map = reinterpret_cast<OrderEntry*>(memory.data());
//     for (std::size_t i = 0; i < capacity; ++i)
//     {
//         std::construct_at(m_entry_map + i);
//     }
// }
// } // namespace mm::book
