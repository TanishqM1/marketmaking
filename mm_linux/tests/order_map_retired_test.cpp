/*
 * tests/order_map_retired_test.cpp: retired. Not compiled (not in CMakeLists.txt), kept for reference.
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
//  * order_map_test: OrderMap over a plain cache-aligned array (no hugepage).
//  *
//  *   insert / find           ->  every field round-trips; ref 0 works; missing -> nullptr; duplicate -> false
//  *   same home               ->  probes forward, wraps past the last slot
//  *   backward-shift          ->  A(h3) B(h4) C(h3): erase A -> C moves to 3, B stays at 4
//  *   full                    ->  capacity - 1 entries, then insert fails until an erase
//  *   shares / price >= 2^31  ->  insert fails (doesn't fit the 31-bit field)
//  *   strided refs            ->  Fibonacci hash still spreads them over many homes
//  *   1M random ops           ->  matches std::unordered_map at every step
//  *   erase(nullptr) / erase(empty slot)  ->  no-op (count unchanged)
//  *   bad capacity (not 2^n, < 1 cache line, overflow) / alignment / size  ->  invalid_argument
//  */
// #include "book/order_map.hpp"
// #include "platform/platform.hpp"
//
// #include <gtest/gtest.h>
//
// #include <cstdint>
// #include <random>
// #include <set>
// #include <stdexcept>
// #include <unordered_map>
// #include <vector>
//
// using namespace mm;
// using namespace mm::book;
//
// namespace
// {
// alignas(kCacheLine) std::byte g_memory[1 << 20];
//
// OrderEntry* slot_at(std::size_t slot)
// {
//     return reinterpret_cast<OrderEntry*>(g_memory) + slot;
// }
//
// // the first `count` refs (from `start` up) whose home in `map` is `target`.
// std::vector<std::uint64_t> refs_with_home(const OrderMap& map, std::size_t target, std::size_t count,
//                                           std::uint64_t start = 1)
// {
//     std::vector<std::uint64_t> refs;
//     for (std::uint64_t ref = start; refs.size() < count; ++ref)
//     {
//         if (map.get_home_slot(ref) == target)
//         {
//             refs.push_back(ref);
//         }
//     }
//     return refs;
// }
// } // namespace
//
// TEST(OrderMap, EntryIs16Bytes)
// {
//     EXPECT_EQ(sizeof(OrderEntry), 16u);
//     EXPECT_EQ(OrderMap::bytes_required(1024), 1024u * 16u);
// }
//
// TEST(OrderMap, InsertFindRoundTrip)
// {
//     OrderMap map{g_memory, 16};
//     ASSERT_TRUE(map.insert({.ref = 42, .shares = 300, .price = 1'752'300, .side = Side::Sell}));
//
//     OrderEntry* entry = map.find(42);
//     ASSERT_NE(entry, nullptr);
//     EXPECT_EQ((*entry).ref, 42u);
//     EXPECT_EQ((*entry).remaining, 300u);
//     EXPECT_EQ((*entry).price, 1'752'300u);
//     EXPECT_EQ((*entry).side, Side::Sell);
//     EXPECT_EQ((*entry).occupied, 1u);
//     EXPECT_EQ(map.size(), 1u);
// }
//
// TEST(OrderMap, RefZeroWorks)
// {
//     OrderMap map{g_memory, 16};
//     EXPECT_EQ(map.find(0), nullptr);
//     ASSERT_TRUE(map.insert({.ref = 0, .shares = 10, .price = 100, .side = Side::Buy}));
//     ASSERT_NE(map.find(0), nullptr);
//     EXPECT_EQ((*map.find(0)).remaining, 10u);
// }
//
// TEST(OrderMap, MissingRefIsNull)
// {
//     OrderMap map{g_memory, 16};
//     ASSERT_TRUE(map.insert({.ref = 1, .shares = 10, .price = 100, .side = Side::Buy}));
//     EXPECT_EQ(map.find(2), nullptr);
// }
//
// TEST(OrderMap, DuplicateRefRejected)
// {
//     OrderMap map{g_memory, 16};
//     ASSERT_TRUE(map.insert({.ref = 7, .shares = 10, .price = 100, .side = Side::Buy}));
//     EXPECT_FALSE(map.insert({.ref = 7, .shares = 99, .price = 999, .side = Side::Sell}));
//     EXPECT_EQ((*map.find(7)).remaining, 10u);
//     EXPECT_EQ(map.size(), 1u);
// }
//
// TEST(OrderMap, SameHomeProbesForward)
// {
//     OrderMap                   map{g_memory, 16};
//     std::vector<std::uint64_t> refs = refs_with_home(map, 5, 3);
//     for (std::uint64_t ref : refs)
//     {
//         ASSERT_TRUE(map.insert({.ref = ref, .shares = 1, .price = 1, .side = Side::Buy}));
//     }
//     EXPECT_EQ(map.find(refs[0]), slot_at(5));
//     EXPECT_EQ(map.find(refs[1]), slot_at(6));
//     EXPECT_EQ(map.find(refs[2]), slot_at(7));
// }
//
// TEST(OrderMap, WrapsPastLastSlot)
// {
//     OrderMap                   map{g_memory, 8};
//     std::vector<std::uint64_t> refs = refs_with_home(map, 7, 3);
//     for (std::uint64_t ref : refs)
//     {
//         ASSERT_TRUE(map.insert({.ref = ref, .shares = 1, .price = 1, .side = Side::Buy}));
//     }
//     EXPECT_EQ(map.find(refs[0]), slot_at(7));
//     EXPECT_EQ(map.find(refs[1]), slot_at(0));
//     EXPECT_EQ(map.find(refs[2]), slot_at(1));
//
//     map.erase(map.find(refs[0]));
//     EXPECT_EQ(map.find(refs[0]), nullptr);
//     EXPECT_EQ(map.find(refs[1]), slot_at(7));
//     EXPECT_EQ(map.find(refs[2]), slot_at(0));
//     EXPECT_EQ((*slot_at(1)).occupied, 0u);
// }
//
// TEST(OrderMap, BackwardShiftSkipsEntriesHomedAfterTheHole)
// {
//     OrderMap      map{g_memory, 16};
//     std::uint64_t a = refs_with_home(map, 3, 1)[0];
//     std::uint64_t b = refs_with_home(map, 4, 1)[0];
//     std::uint64_t c = refs_with_home(map, 3, 1, a + 1)[0];
//
//     ASSERT_TRUE(map.insert({.ref = a, .shares = 1, .price = 1, .side = Side::Buy}));
//     ASSERT_TRUE(map.insert({.ref = b, .shares = 2, .price = 2, .side = Side::Buy}));
//     ASSERT_TRUE(map.insert({.ref = c, .shares = 3, .price = 3, .side = Side::Buy}));
//     ASSERT_EQ(map.find(a), slot_at(3));
//     ASSERT_EQ(map.find(b), slot_at(4));
//     ASSERT_EQ(map.find(c), slot_at(5));
//
//     map.erase(map.find(a));
//     EXPECT_EQ(map.find(a), nullptr);
//     EXPECT_EQ(map.find(c), slot_at(3));
//     EXPECT_EQ(map.find(b), slot_at(4));
//     EXPECT_EQ((*slot_at(5)).occupied, 0u);
//     EXPECT_EQ(map.size(), 2u);
// }
//
// TEST(OrderMap, EraseNullOrEmptySlotIsNoOp)
// {
//     OrderMap map{g_memory, 16};
//     ASSERT_TRUE(map.insert({.ref = 5, .shares = 1, .price = 1, .side = Side::Buy}));
//
//     map.erase(map.find(99));
//     map.erase(nullptr);
//     std::size_t empty_slot = (map.get_home_slot(5) + 1) & 15;
//     map.erase(slot_at(empty_slot));
//
//     EXPECT_EQ(map.size(), 1u);
//     EXPECT_NE(map.find(5), nullptr);
// }
//
// TEST(OrderMap, FullAtCapacityMinusOne)
// {
//     OrderMap map{g_memory, 8};
//     for (std::uint64_t ref = 0; ref < 7; ++ref)
//     {
//         ASSERT_TRUE(map.insert({.ref = ref, .shares = 1, .price = 1, .side = Side::Buy}));
//     }
//     EXPECT_FALSE(map.insert({.ref = 100, .shares = 1, .price = 1, .side = Side::Buy}));
//     EXPECT_EQ(map.find(100), nullptr);
//     for (std::uint64_t ref = 0; ref < 7; ++ref)
//     {
//         EXPECT_NE(map.find(ref), nullptr);
//     }
//
//     map.erase(map.find(3));
//     EXPECT_TRUE(map.insert({.ref = 100, .shares = 1, .price = 1, .side = Side::Buy}));
//     EXPECT_NE(map.find(100), nullptr);
// }
//
// TEST(OrderMap, FieldsPast31BitsRejected)
// {
//     OrderMap map{g_memory, 16};
//     EXPECT_FALSE(map.insert({.ref = 1, .shares = MAX_FIELD_VALUE + 1, .price = 100, .side = Side::Buy}));
//     EXPECT_FALSE(map.insert({.ref = 2, .shares = 100, .price = MAX_FIELD_VALUE + 1, .side = Side::Buy}));
//     ASSERT_TRUE(map.insert({.ref = 3, .shares = MAX_FIELD_VALUE, .price = MAX_FIELD_VALUE, .side = Side::Sell}));
//     EXPECT_EQ((*map.find(3)).remaining, MAX_FIELD_VALUE);
//     EXPECT_EQ((*map.find(3)).price, MAX_FIELD_VALUE);
//     EXPECT_EQ((*map.find(3)).side, Side::Sell);
//     EXPECT_EQ(map.size(), 1u);
// }
//
// TEST(OrderMap, StridedRefsSpreadAcrossHomes)
// {
//     OrderMap              map{g_memory, 1024};
//     std::set<std::size_t> homes;
//     for (std::uint64_t i = 0; i < 512; ++i)
//     {
//         homes.insert(map.get_home_slot(i * 1024));
//     }
//     EXPECT_GE(homes.size(), 450u);
// }
//
// TEST(OrderMap, MatchesUnorderedMapOverRandomOps)
// {
//     constexpr std::size_t CAPACITY = 4096;
//     OrderMap              map{g_memory, CAPACITY};
//
//     struct Order
//     {
//         std::uint32_t shares;
//         std::uint32_t price;
//         Side          side;
//     };
//     std::unordered_map<std::uint64_t, Order> reference;
//     std::vector<std::uint64_t>               live;
//
//     std::mt19937_64 rng{12345};
//     std::uint64_t   next_ref = 0;
//
//     for (int op = 0; op < 1'000'000; ++op)
//     {
//         bool          insert_heavy = (op / 100'000) % 2 == 0;
//         std::uint64_t roll         = rng() % 100;
//
//         if (roll < (insert_heavy ? 60u : 30u))
//         {
//             next_ref += 1 + rng() % 8;
//             Order order{static_cast<std::uint32_t>(rng() % 10'000), static_cast<std::uint32_t>(rng() % 5'000'000),
//                         rng() % 2 == 0 ? Side::Buy : Side::Sell};
//             bool inserted = map.insert({.ref = next_ref, .shares = order.shares, .price = order.price, .side = order.side});
//             ASSERT_EQ(inserted, reference.size() < CAPACITY - 1);
//             if (inserted)
//             {
//                 reference.emplace(next_ref, order);
//                 live.push_back(next_ref);
//             }
//         }
//         else if (roll < 85 && !live.empty())
//         {
//             std::size_t   pick = rng() % live.size();
//             std::uint64_t ref  = live[pick];
//             live[pick]         = live.back();
//             live.pop_back();
//             reference.erase(ref);
//
//             OrderEntry* entry = map.find(ref);
//             ASSERT_NE(entry, nullptr);
//             map.erase(entry);
//             ASSERT_EQ(map.find(ref), nullptr);
//         }
//         else if (!live.empty())
//         {
//             std::uint64_t ref   = live[rng() % live.size()];
//             OrderEntry*   entry = map.find(ref);
//             ASSERT_NE(entry, nullptr);
//             const Order& order = reference.at(ref);
//             ASSERT_EQ((*entry).remaining, order.shares);
//             ASSERT_EQ((*entry).price, order.price);
//             ASSERT_EQ((*entry).side, order.side);
//             ASSERT_EQ(map.find(next_ref + 1), nullptr);
//         }
//         ASSERT_EQ(map.size(), reference.size());
//     }
//
//     for (const auto& [ref, order] : reference)
//     {
//         OrderEntry* entry = map.find(ref);
//         ASSERT_NE(entry, nullptr);
//         EXPECT_EQ((*entry).remaining, order.shares);
//     }
// }
//
// TEST(OrderMap, BadCapacityThrows)
// {
//     EXPECT_THROW(OrderMap(g_memory, 0), std::invalid_argument);
//     EXPECT_THROW(OrderMap(g_memory, 1), std::invalid_argument);
//     EXPECT_THROW(OrderMap(g_memory, 6), std::invalid_argument);
//     EXPECT_THROW(OrderMap(g_memory, kCacheLine / sizeof(OrderEntry) / 2), std::invalid_argument);
//     EXPECT_THROW((void)OrderMap::bytes_required(std::size_t{1} << 62), std::invalid_argument);
//     EXPECT_EQ(OrderMap::bytes_required(kCacheLine / sizeof(OrderEntry)), kCacheLine);
// }
//
// TEST(OrderMap, MisalignedMemoryThrows)
// {
//     std::span<std::byte> shifted{g_memory + 8, sizeof(g_memory) - 8};
//     EXPECT_THROW(OrderMap(shifted, 16), std::invalid_argument);
// }
//
// TEST(OrderMap, MemoryTooSmallThrows)
// {
//     std::span<std::byte> small{g_memory, OrderMap::bytes_required(16) - 1};
//     EXPECT_THROW(OrderMap(small, 16), std::invalid_argument);
// }
