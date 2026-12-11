/*
 * book/order_map_retired.hpp: retired. Not compiled (not in CMakeLists.txt), kept for reference.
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
//  * book/order_map: one stock's live orders, ref -> {remaining shares, price, side}.
//  *
//  * A flat array of 16-byte OrderEntry slots carved from the hugepage (nothing is
//  * allocated here). Open addressing: an order lives at its home slot, or the first
//  * free slot after it (linear probing, wrapping at the end).
//  *
//  *   get_home_slot(ref) = (ref * 0x9E3779B97F4A7C15) >> (64 - log2(capacity))
//  *   Fibonacci hash: the multiply mixes every bit of ref into the TOP bits, the shift
//  *   keeps the top log2(capacity) of them (the low bits of a product are poorly mixed).
//  *
//  *   OrderEntry (16 B, 8 per 128 B line):
//  *   [ ref 8 B | remaining :31  occupied :1 | price :31  side :1 ]
//  *
//  * Invariant: no empty slot between an entry's home and the slot it sits in, so
//  * find() can stop at the first empty slot.
//  *
//  * erase() keeps it with backward-shift: walk from the hole to the next empty slot.
//  * An entry at j moves into the hole when its home is at or before the hole
//  * (distance(home, j) >= distance(hole, j)), and j becomes the hole. An entry whose
//  * home is after the hole stays put, and the walk continues past it.
//  *
//  *   slots 3..6:  [ A(home 3) | B(home 4) | C(home 3) | empty ]     erase A, hole = 3
//  *                  B: home 4 is after the hole -> stays, keep walking
//  *                  C: home 3 is at the hole    -> moves to 3, hole = 5
//  *                  slot 6 empty -> stop, clear slot 5
//  *                [ C         | B         | empty     | empty ]
//  *
//  * Full = capacity - 1 entries: one slot always stays empty, so every probe stops.
//  * erase() moves entries: an OrderEntry* held across an erase is stale.
//  */
// #pragma once
//
// #include <cstddef>
// #include <cstdint>
// #include <span>
//
// namespace mm::book
// {
//     // enum; stored as 1 byte :D 
// enum class Side : std::uint8_t
// {
//     Buy  = 0,
//     Sell = 1,
// };
//
// // stored in the ordermap (NOT the orderbook! the structure that holds orders.)
// // traditionallty it would be a hashmap as such:
// // {
// //     ref: order_info (struct)
// // }
// struct OrderEntry
// // struct stored in 16 bytes.
// // occuped & side both need 1 bit (1/0), so they use the last bit in remaining/price for this. 
// {
//     std::uint64_t ref;
//     std::uint32_t remaining : 31;
//     std::uint32_t occupied : 1;
//     std::uint32_t price : 31;
//     Side          side : 1;
// };
//
// static_assert(sizeof(OrderEntry) == 16, "8 entries per 128 B cache line");
//
// // constats for max amount we can hold in the uint32_t (with -1 bit).
// // the FIBBONACI_MULTIPLIER helps split orders evenly (not just stored one after the other).
// inline constexpr std::uint32_t MAX_FIELD_VALUE      = (std::uint32_t{1} << 31) - 1;
// inline constexpr std::uint64_t FIBONACCI_MULTIPLIER = 0x9E3779B97F4A7C15;
//
// struct NewOrder
// {
//     std::uint64_t ref;
//     std::uint32_t shares;
//     std::uint32_t price;
//     Side          side;
// };
//
// class OrderMap
// {
//   public:
//     // helper to check how many bytes we need. throws if the capacity isn't usable (startup only).
//     [[nodiscard]] static std::size_t bytes_required(std::size_t capacity);
//
//     // constructor that returns <start ptr, capacity> of a new ordermap.
//     OrderMap(std::span<std::byte> memory, std::size_t capacity);
//
//     // ensure copy semantics are disabled. (makes sure we cannot have a second reference. the whole out-of-scope deletion edge case).
//     OrderMap(const OrderMap&)            = delete;
//     OrderMap& operator=(const OrderMap&) = delete;
//
//     // getter for capacity, current size
//     [[nodiscard]] std::size_t capacity() const noexcept { return m_capacity; }
//     [[nodiscard]] std::size_t size() const noexcept { return m_count; }
//
//     // finding the home slot based on a given ref. 
//     
//     // it's in the hpp file because multilpe other functions call it, so putting it this file make it automatically
//     // inlined in all the other scenarios at compile time.
//     [[nodiscard]] std::size_t get_home_slot(std::uint64_t ref) const noexcept
//     {
//         return static_cast<std::size_t>((ref * FIBONACCI_MULTIPLIER) >> m_shift);
//     }
//
//     // takes in a struct reference of details needed for {ref, shares, price, side}.
//     // we will squeeze it into 16 bytes in this function.
//     [[nodiscard]] bool insert(const NewOrder& order) noexcept
//     {
//         // if (# of orders == cap) || (shares/price is > max storable value), return
//         if (m_count == m_capacity - 1 || order.shares > MAX_FIELD_VALUE || order.price > MAX_FIELD_VALUE) [[unlikely]]
//         {
//             return false;
//         }
//         // start at home slot, then start linear probing.
//         // if we find the ref (duplicate...) then return.
//         std::size_t index = get_home_slot(order.ref);
//         while (m_entry_map[index].occupied)
//         {
//             if (m_entry_map[index].ref == order.ref)
//             {
//                 return false;
//             }
//             index = (index + 1) & m_mask;
//         }
//         // add the orderentry (pack it into 16 bytes), increase count and return true (positive)
//         m_entry_map[index] = OrderEntry{
//             .ref = order.ref, .remaining = order.shares, .occupied = 1, .price = order.price, .side = order.side};
//         ++m_count;
//         return true;
//     }
//
//     // to find an order, start at the home lot, and continue checking.
//
//     // if we encounter an empty slot, we can return early, otherwise we go until we find a matching ref, and return
//     // a pointer to it (which is the start of an "OrderEntry" struct).
//     [[nodiscard]] OrderEntry* find(std::uint64_t ref) noexcept
//     {
//         std::size_t index = get_home_slot(ref);
//         while (m_entry_map[index].occupied)
//         {
//             if (m_entry_map[index].ref == ref)
//             {
//                 return &m_entry_map[index];
//             }
//             index = (index + 1) & m_mask;
//         }
//         // Not Found case.
//         return nullptr;
//     }
//
//     // to remove an order, we take the pointer find() returned (no second probe), empty its slot,
//     // then backward-shift later entries into the hole. a nullptr (order not in the map) does nothing.
//     void erase(OrderEntry* entry) noexcept
//     {
//         if (entry == nullptr || !(*entry).occupied) [[unlikely]]
//         {
//             return;
//         }
//         std::size_t hole  = static_cast<std::size_t>(entry - m_entry_map);
//         std::size_t index = (hole + 1) & m_mask;
//         while (m_entry_map[index].occupied)
//         {
//             std::size_t entry_home = get_home_slot(m_entry_map[index].ref);
//             if (((index - entry_home) & m_mask) >= ((index - hole) & m_mask))
//             {
//                 m_entry_map[hole] = m_entry_map[index];
//                 hole              = index;
//             }
//             index = (index + 1) & m_mask;
//         }
//         m_entry_map[hole] = OrderEntry{};
//         --m_count;
//     }
//
//   private:
//     OrderEntry* m_entry_map{nullptr}; // array that is from the hugepage, this is what holds all the orders. (ordermap.m_entry_map)
//     std::size_t m_capacity{0}; // total # of slots (power of 2)
//     std::size_t m_mask{0}; // equal to {capacity-1}, used for wrapping to appropriate index.
//     unsigned    m_shift{0}; // used in the hash: 64 - log2(capacity). keeps the top log2(capacity) bits of the 64-bit product (16 bits for 2^16 slots).
//     std::size_t m_count{0}; // # of orders that are currently stored in the map.
// };
// } // namespace mm::book
