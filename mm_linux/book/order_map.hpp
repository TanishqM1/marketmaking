/*
 * book/order_map: one stock's live orders, ref -> pool slot.
 *
 * ITCH order refs are 8 bytes and only promised to be unique for the day: not dense, and
 * (since the 2009-02-03 spec change) not promised to increase. So the book can't use the
 * ref as an array index. This open-addressing hash map turns a ref into the slot of the
 * order in the book's pool. The pool never moves orders, so moving map entries around
 * (backward-shift delete) breaks nothing.
 *
 *   home(ref) = (ref * 0x9E3779B97F4A7C15) >> (64 - log2(capacity))      Fibonacci hash
 *   find: start at home, walk forward (linear probing, wrapping) to the ref or an empty entry
 *
 *   MapEntry (16 B):  [ ref 8 B | slot 4 B | pad 4 B ]      empty = slot NO_SLOT
 *
 *   erase keeps "no empty entry between an entry's home and where it sits" with backward
 *   shift: walk from the hole to the next empty entry; an entry whose home is at or before
 *   the hole moves into it and becomes the new hole.
 *
 *   entries 3..6:  [ A(home 3) | B(home 4) | C(home 3) | empty ]     erase A, hole = 3
 *                  B: home 4 is after the hole -> stays
 *                  C: home 3 is at the hole    -> moves to 3, hole = 5
 *                [ C         | B         | empty     | empty ]
 *
 * Full = capacity - 1 entries (one stays empty so every probe stops). The book sizes the
 * map at >= 2x its pool, so the load stays <= 0.5 and insert never sees full.
 * An MapEntry* from find() is valid until the next insert or erase.
 */
#pragma once

#include <cstddef>
#include <cstdint>
#include <span>

namespace mm::book
{
inline constexpr std::uint32_t NO_SLOT              = 0xFFFFFFFF;
inline constexpr std::uint64_t FIBONACCI_MULTIPLIER = 0x9E3779B97F4A7C15;

struct MapEntry
{
    std::uint64_t ref;
    std::uint32_t slot;
    std::uint32_t pad;
};

static_assert(sizeof(MapEntry) == 16, "8 entries per 128 B cache line");

class OrderMap
{
  public:
    [[nodiscard]] static std::size_t bytes_required(std::size_t capacity);

    OrderMap() = default;
    OrderMap(std::span<std::byte> memory, std::size_t capacity);

    // size capacity of map
    [[nodiscard]] std::size_t capacity() const noexcept { return m_capacity; }
    [[nodiscard]] std::size_t size() const noexcept { return m_count; }
    
    [[nodiscard]] std::size_t home(std::uint64_t ref) const noexcept
    {
        return static_cast<std::size_t>((ref * FIBONACCI_MULTIPLIER) >> m_shift);
    }

    [[nodiscard]] MapEntry* find(std::uint64_t ref) noexcept
    {
        std::size_t index = home(ref);
        while (m_entries[index].slot != NO_SLOT)
        {
            if (m_entries[index].ref == ref)
            {
                return &m_entries[index];
            }
            index = (index + 1) & m_mask;
        }
        return nullptr;
    }

    [[nodiscard]] const MapEntry* find(std::uint64_t ref) const noexcept
    {
        std::size_t index = home(ref);
        while (m_entries[index].slot != NO_SLOT)
        {
            if (m_entries[index].ref == ref)
            {
                return &m_entries[index];
            }
            index = (index + 1) & m_mask;
        }
        return nullptr;
    }

    [[nodiscard]] bool insert(std::uint64_t ref, std::uint32_t slot) noexcept
    {
        if (m_count == m_capacity - 1) [[unlikely]]
        {
            return false;
        }
        std::size_t index = home(ref);
        while (m_entries[index].slot != NO_SLOT)
        {
            if (m_entries[index].ref == ref)
            {
                return false;
            }
            index = (index + 1) & m_mask;
        }
        m_entries[index] = MapEntry{.ref = ref, .slot = slot, .pad = 0};
        ++m_count;
        return true;
    }

    void erase(MapEntry* entry) noexcept
    {
        std::size_t hole  = static_cast<std::size_t>(entry - m_entries);
        std::size_t index = (hole + 1) & m_mask;
        while (m_entries[index].slot != NO_SLOT)
        {
            std::size_t entry_home = home(m_entries[index].ref);
            if (((index - entry_home) & m_mask) >= ((index - hole) & m_mask))
            {
                m_entries[hole] = m_entries[index];
                hole            = index;
            }
            index = (index + 1) & m_mask;
        }
        m_entries[hole] = MapEntry{.ref = 0, .slot = NO_SLOT, .pad = 0};
        --m_count;
    }

    void clear() noexcept;

  private:
    MapEntry* m_entries{nullptr};
    std::size_t m_capacity{0};
    std::size_t m_mask{0};
    unsigned    m_shift{0};
    std::size_t m_count{0};
};
} // namespace mm::book
