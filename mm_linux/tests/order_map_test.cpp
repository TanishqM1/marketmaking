/*
 * order_map_test: OrderMap over a plain cache-aligned array (no hugepage).
 *
 *   insert / find           ->  ref -> slot round-trips; ref 0 and 2^64-1 work; missing -> nullptr
 *   duplicate               ->  insert returns false, the first slot stays
 *   same home               ->  probes forward, wraps past the last entry
 *   backward-shift          ->  A(h3) B(h4) C(h3): erase A -> C moves to 3, B stays at 4
 *   full                    ->  capacity - 1 entries, then insert fails until an erase
 *   real-data refs          ->  random 64-bit, strided, and descending refs still spread over many homes
 *   1M random ops           ->  matches std::unordered_map at every step (random 64-bit refs)
 *   clear                   ->  empty, and usable again
 *   bad capacity / size  ->  invalid_argument   (alignment: HugepageAllocator's job, memory_test)
 *   not copyable, no default constructor (it points at memory it doesn't own: a copy would share the
 *   entries but keep its own count)
 */
#include "book/order_map.hpp"
#include "platform/platform.hpp"

#include <gtest/gtest.h>

#include <cstdint>
#include <random>
#include <set>
#include <stdexcept>
#include <type_traits>
#include <unordered_map>
#include <vector>

using namespace mm;
using namespace mm::book;

namespace
{
alignas(kCacheLine) std::byte g_memory[1 << 20];

const OrderMapEntry* entry_at(std::size_t index)
{
    return reinterpret_cast<const OrderMapEntry*>(g_memory) + index;
}

// the first `count` refs (from `start` up) whose home in `map` is `target`.
std::vector<std::uint64_t> refs_with_home(const OrderMap& map, std::size_t target, std::size_t count,
                                          std::uint64_t start = 1)
{
    std::vector<std::uint64_t> refs;
    for (std::uint64_t ref = start; refs.size() < count; ++ref)
    {
        if (map.home(ref) == target)
        {
            refs.push_back(ref);
        }
    }
    return refs;
}
} // namespace

static_assert(!std::is_copy_constructible_v<OrderMap> && !std::is_copy_assignable_v<OrderMap>);
static_assert(!std::is_default_constructible_v<OrderMap>);

TEST(OrderMap, EntryIs16Bytes)
{
    EXPECT_EQ(sizeof(OrderMapEntry), 16u);
    EXPECT_EQ(OrderMap::bytes_required(1024), 1024u * 16u);
}

TEST(OrderMap, InsertFindRoundTrip)
{
    OrderMap map{g_memory, 1024};
    EXPECT_TRUE(map.insert(42, 7));
    EXPECT_TRUE(map.insert(0, 8));
    EXPECT_TRUE(map.insert(~std::uint64_t{0}, 9));
    EXPECT_EQ(map.size(), 3u);

    ASSERT_NE(map.find(42), nullptr);
    EXPECT_EQ((*map.find(42)).record_slot, 7u);
    EXPECT_EQ((*map.find(0)).record_slot, 8u);
    EXPECT_EQ((*map.find(~std::uint64_t{0})).record_slot, 9u);
    EXPECT_EQ(map.find(43), nullptr);
}

TEST(OrderMap, DuplicateInsertFails)
{
    OrderMap map{g_memory, 1024};
    EXPECT_TRUE(map.insert(42, 7));
    EXPECT_FALSE(map.insert(42, 8));
    EXPECT_EQ((*map.find(42)).record_slot, 7u);
    EXPECT_EQ(map.size(), 1u);
}

TEST(OrderMap, SameHomeProbesForwardAndWraps)
{
    OrderMap                   map{g_memory, 64};
    std::vector<std::uint64_t> refs = refs_with_home(map, 63, 3);
    for (std::uint32_t i = 0; i < refs.size(); ++i)
    {
        ASSERT_TRUE(map.insert(refs[i], i));
    }
    EXPECT_EQ((*entry_at(63)).ref, refs[0]);
    EXPECT_EQ((*entry_at(0)).ref, refs[1]);
    EXPECT_EQ((*entry_at(1)).ref, refs[2]);
    for (std::uint32_t i = 0; i < refs.size(); ++i)
    {
        EXPECT_EQ((*map.find(refs[i])).record_slot, i);
    }
}

TEST(OrderMap, EraseBackwardShifts)
{
    OrderMap      map{g_memory, 64};
    std::uint64_t a = refs_with_home(map, 3, 1)[0];
    std::uint64_t b = refs_with_home(map, 4, 1)[0];
    std::uint64_t c = refs_with_home(map, 3, 1, a + 1)[0];
    ASSERT_TRUE(map.insert(a, 1));
    ASSERT_TRUE(map.insert(b, 2));
    ASSERT_TRUE(map.insert(c, 3));
    ASSERT_EQ((*entry_at(5)).ref, c);

    map.erase(map.find(a));
    EXPECT_EQ((*entry_at(3)).ref, c);
    EXPECT_EQ((*entry_at(4)).ref, b);
    EXPECT_EQ((*entry_at(5)).record_slot, NO_SLOT);
    EXPECT_EQ(map.find(a), nullptr);
    EXPECT_EQ((*map.find(b)).record_slot, 2u);
    EXPECT_EQ((*map.find(c)).record_slot, 3u);
    EXPECT_EQ(map.size(), 2u);
}

TEST(OrderMap, FullAtCapacityMinusOne)
{
    OrderMap map{g_memory, 64};
    for (std::uint32_t i = 0; i < 63; ++i)
    {
        ASSERT_TRUE(map.insert(1000 + i, i));
    }
    EXPECT_FALSE(map.insert(5000, 99));
    map.erase(map.find(1000));
    EXPECT_TRUE(map.insert(5000, 99));
    EXPECT_EQ((*map.find(5000)).record_slot, 99u);
}

TEST(OrderMap, RealDataRefPatternsSpread)
{
    std::mt19937_64 rng{7};
    for (int pattern = 0; pattern < 3; ++pattern)
    {
        OrderMap              map{g_memory, 4096};
        std::set<std::size_t> homes;
        for (std::uint64_t i = 0; i < 1000; ++i)
        {
            std::uint64_t ref = pattern == 0 ? rng() : pattern == 1 ? i * 4096 : (std::uint64_t{1} << 40) - i * 17;
            homes.insert(map.home(ref));
        }
        EXPECT_GT(homes.size(), 700u) << "pattern " << pattern;
    }
}

TEST(OrderMap, MatchesUnorderedMapOverRandomOps)
{
    OrderMap                                         map{g_memory, 1 << 14};
    std::unordered_map<std::uint64_t, std::uint32_t> reference;
    std::vector<std::uint64_t>                       live;
    std::mt19937_64                                  rng{99};

    for (int op = 0; op < 1'000'000; ++op)
    {
        bool grow = live.empty() || (live.size() < 6000 && rng() % 2 == 0);
        if (grow)
        {
            std::uint64_t ref  = rng();
            std::uint32_t slot = static_cast<std::uint32_t>(op);
            ASSERT_EQ(map.insert(ref, slot), !reference.contains(ref));
            if (reference.emplace(ref, slot).second)
            {
                live.push_back(ref);
            }
        }
        else
        {
            std::size_t    at  = rng() % live.size();
            std::uint64_t  ref = live[at];
            OrderMapEntry* hit = map.find(ref);
            ASSERT_NE(hit, nullptr) << "op " << op;
            ASSERT_EQ((*hit).record_slot, reference.at(ref));
            map.erase(hit);
            reference.erase(ref);
            live[at] = live.back();
            live.pop_back();
            ASSERT_EQ(map.find(ref), nullptr);
        }
        ASSERT_EQ(map.size(), reference.size());
        if (op % 50'000 == 0)
        {
            for (const auto& [ref, slot] : reference)
            {
                ASSERT_NE(map.find(ref), nullptr);
                ASSERT_EQ((*map.find(ref)).record_slot, slot);
            }
        }
    }
}

TEST(OrderMap, ClearEmptiesAndStaysUsable)
{
    OrderMap map{g_memory, 1024};
    for (std::uint32_t i = 0; i < 500; ++i)
    {
        ASSERT_TRUE(map.insert(i * 7919, i));
    }
    map.clear();
    EXPECT_EQ(map.size(), 0u);
    EXPECT_EQ(map.find(7919), nullptr);
    EXPECT_TRUE(map.insert(7919, 3));
    EXPECT_EQ((*map.find(7919)).record_slot, 3u);
}

TEST(OrderMap, BadSetupThrows)
{
    EXPECT_THROW(static_cast<void>(OrderMap::bytes_required(0)), std::invalid_argument);
    EXPECT_THROW(static_cast<void>(OrderMap::bytes_required(1000)), std::invalid_argument);
    EXPECT_THROW(static_cast<void>(OrderMap::bytes_required(kCacheLine / sizeof(OrderMapEntry) / 2)), std::invalid_argument);
    EXPECT_THROW(static_cast<void>(OrderMap::bytes_required(std::size_t{1} << 62)), std::invalid_argument);

    std::span<std::byte> memory{g_memory};
    EXPECT_THROW((OrderMap{memory.first(64 * 16 - kCacheLine), 64}), std::invalid_argument);
}
