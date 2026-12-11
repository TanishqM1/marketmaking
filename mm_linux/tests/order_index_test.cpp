/*
 * order_index_test: OrderIndex over a plain cache-aligned array (no hugepage).
 *
 *   insert / find           ->  ref -> slot round-trips; ref 0 and 2^64-1 work; missing -> nullptr
 *   duplicate               ->  insert returns false, the first slot stays
 *   same home               ->  probes forward, wraps past the last entry
 *   backward-shift          ->  A(h3) B(h4) C(h3): erase A -> C moves to 3, B stays at 4
 *   full                    ->  capacity - 1 entries, then insert fails until an erase
 *   real-data refs          ->  random 64-bit, strided, and descending refs still spread over many homes
 *   1M random ops           ->  matches std::unordered_map at every step (random 64-bit refs)
 *   clear                   ->  empty, and usable again
 *   bad capacity / alignment / size  ->  invalid_argument
 */
#include "book/order_index.hpp"
#include "platform/platform.hpp"

#include <gtest/gtest.h>

#include <cstdint>
#include <random>
#include <set>
#include <stdexcept>
#include <unordered_map>
#include <vector>

using namespace mm;
using namespace mm::book;

namespace
{
alignas(kCacheLine) std::byte g_memory[1 << 20];

const IndexEntry* entry_at(std::size_t index)
{
    return reinterpret_cast<const IndexEntry*>(g_memory) + index;
}

// the first `count` refs (from `start` up) whose home in `index` is `target`.
std::vector<std::uint64_t> refs_with_home(const OrderIndex& index, std::size_t target, std::size_t count,
                                          std::uint64_t start = 1)
{
    std::vector<std::uint64_t> refs;
    for (std::uint64_t ref = start; refs.size() < count; ++ref)
    {
        if (index.home(ref) == target)
        {
            refs.push_back(ref);
        }
    }
    return refs;
}
} // namespace

TEST(OrderIndex, EntryIs16Bytes)
{
    EXPECT_EQ(sizeof(IndexEntry), 16u);
    EXPECT_EQ(OrderIndex::bytes_required(1024), 1024u * 16u);
}

TEST(OrderIndex, InsertFindRoundTrip)
{
    OrderIndex index{g_memory, 1024};
    EXPECT_TRUE(index.insert(42, 7));
    EXPECT_TRUE(index.insert(0, 8));
    EXPECT_TRUE(index.insert(~std::uint64_t{0}, 9));
    EXPECT_EQ(index.size(), 3u);

    ASSERT_NE(index.find(42), nullptr);
    EXPECT_EQ((*index.find(42)).slot, 7u);
    EXPECT_EQ((*index.find(0)).slot, 8u);
    EXPECT_EQ((*index.find(~std::uint64_t{0})).slot, 9u);
    EXPECT_EQ(index.find(43), nullptr);
}

TEST(OrderIndex, DuplicateInsertFails)
{
    OrderIndex index{g_memory, 1024};
    EXPECT_TRUE(index.insert(42, 7));
    EXPECT_FALSE(index.insert(42, 8));
    EXPECT_EQ((*index.find(42)).slot, 7u);
    EXPECT_EQ(index.size(), 1u);
}

TEST(OrderIndex, SameHomeProbesForwardAndWraps)
{
    OrderIndex                 index{g_memory, 64};
    std::vector<std::uint64_t> refs = refs_with_home(index, 63, 3);
    for (std::uint32_t i = 0; i < refs.size(); ++i)
    {
        ASSERT_TRUE(index.insert(refs[i], i));
    }
    EXPECT_EQ((*entry_at(63)).ref, refs[0]);
    EXPECT_EQ((*entry_at(0)).ref, refs[1]);
    EXPECT_EQ((*entry_at(1)).ref, refs[2]);
    for (std::uint32_t i = 0; i < refs.size(); ++i)
    {
        EXPECT_EQ((*index.find(refs[i])).slot, i);
    }
}

TEST(OrderIndex, EraseBackwardShifts)
{
    OrderIndex    index{g_memory, 64};
    std::uint64_t a = refs_with_home(index, 3, 1)[0];
    std::uint64_t b = refs_with_home(index, 4, 1)[0];
    std::uint64_t c = refs_with_home(index, 3, 1, a + 1)[0];
    ASSERT_TRUE(index.insert(a, 1));
    ASSERT_TRUE(index.insert(b, 2));
    ASSERT_TRUE(index.insert(c, 3));
    ASSERT_EQ((*entry_at(5)).ref, c);

    index.erase(index.find(a));
    EXPECT_EQ((*entry_at(3)).ref, c);
    EXPECT_EQ((*entry_at(4)).ref, b);
    EXPECT_EQ((*entry_at(5)).slot, NO_SLOT);
    EXPECT_EQ(index.find(a), nullptr);
    EXPECT_EQ((*index.find(b)).slot, 2u);
    EXPECT_EQ((*index.find(c)).slot, 3u);
    EXPECT_EQ(index.size(), 2u);
}

TEST(OrderIndex, FullAtCapacityMinusOne)
{
    OrderIndex index{g_memory, 64};
    for (std::uint32_t i = 0; i < 63; ++i)
    {
        ASSERT_TRUE(index.insert(1000 + i, i));
    }
    EXPECT_FALSE(index.insert(5000, 99));
    index.erase(index.find(1000));
    EXPECT_TRUE(index.insert(5000, 99));
    EXPECT_EQ((*index.find(5000)).slot, 99u);
}

TEST(OrderIndex, RealDataRefPatternsSpread)
{
    std::mt19937_64 rng{7};
    for (int pattern = 0; pattern < 3; ++pattern)
    {
        OrderIndex            index{g_memory, 4096};
        std::set<std::size_t> homes;
        for (std::uint64_t i = 0; i < 1000; ++i)
        {
            std::uint64_t ref = pattern == 0 ? rng() : pattern == 1 ? i * 4096 : (std::uint64_t{1} << 40) - i * 17;
            homes.insert(index.home(ref));
        }
        EXPECT_GT(homes.size(), 700u) << "pattern " << pattern;
    }
}

TEST(OrderIndex, MatchesUnorderedMapOverRandomOps)
{
    OrderIndex                                       index{g_memory, 1 << 14};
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
            ASSERT_EQ(index.insert(ref, slot), !reference.contains(ref));
            if (reference.emplace(ref, slot).second)
            {
                live.push_back(ref);
            }
        }
        else
        {
            std::size_t   at  = rng() % live.size();
            std::uint64_t ref = live[at];
            IndexEntry*   hit = index.find(ref);
            ASSERT_NE(hit, nullptr) << "op " << op;
            ASSERT_EQ((*hit).slot, reference.at(ref));
            index.erase(hit);
            reference.erase(ref);
            live[at] = live.back();
            live.pop_back();
            ASSERT_EQ(index.find(ref), nullptr);
        }
        ASSERT_EQ(index.size(), reference.size());
        if (op % 50'000 == 0)
        {
            for (const auto& [ref, slot] : reference)
            {
                ASSERT_NE(index.find(ref), nullptr);
                ASSERT_EQ((*index.find(ref)).slot, slot);
            }
        }
    }
}

TEST(OrderIndex, ClearEmptiesAndStaysUsable)
{
    OrderIndex index{g_memory, 1024};
    for (std::uint32_t i = 0; i < 500; ++i)
    {
        ASSERT_TRUE(index.insert(i * 7919, i));
    }
    index.clear();
    EXPECT_EQ(index.size(), 0u);
    EXPECT_EQ(index.find(7919), nullptr);
    EXPECT_TRUE(index.insert(7919, 3));
    EXPECT_EQ((*index.find(7919)).slot, 3u);
}

TEST(OrderIndex, BadSetupThrows)
{
    EXPECT_THROW(static_cast<void>(OrderIndex::bytes_required(0)), std::invalid_argument);
    EXPECT_THROW(static_cast<void>(OrderIndex::bytes_required(1000)), std::invalid_argument);
    EXPECT_THROW(static_cast<void>(OrderIndex::bytes_required(kCacheLine / sizeof(IndexEntry) / 2)), std::invalid_argument);
    EXPECT_THROW(static_cast<void>(OrderIndex::bytes_required(std::size_t{1} << 62)), std::invalid_argument);

    std::span<std::byte> memory{g_memory};
    EXPECT_THROW((OrderIndex{memory.subspan(8), 64}), std::invalid_argument);
    EXPECT_THROW((OrderIndex{memory.first(64 * 16 - kCacheLine), 64}), std::invalid_argument);
}
