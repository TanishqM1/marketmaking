/*
 * platform: compile-time constants that depend on the CPU we build for.
 *
 * kCacheLine is the size of one cache line: the unit the CPU moves between RAM,
 * its caches and other cores. Anything two cores write separately (the ring's
 * head and tail) goes on its own line, or every write bounces the line between
 * cores (false sharing).
 *
 *   x86-64 (Intel / AMD) ....... 64 bytes
 *   Apple M-series (this Mac) .. 128 bytes  (the Lima VM wrongly reports 64)
 *   other ARM .................. often 64, so 128 is the safe guess on aarch64:
 *                                over-aligning wastes padding, under-aligning
 *                                brings false sharing back.
 *
 * It must be a compile-time constant because alignas() needs one. Override per
 * machine with:  cmake -DMM_CACHE_LINE=64 ...
 *
 * kFalseSharingAlign (at least 128) is for data two cores write separately. Intel's
 * adjacent-line prefetcher fetches 64 B lines in pairs, so two neighbouring 64 B lines
 * can still bounce between cores; 128 B apart rules that out on every machine.
 *
 *   round_up(bytes, alignment)  bytes rounded up to a multiple of alignment   (100, 64) -> 128
 */
#pragma once

#include <algorithm>
#include <bit>
#include <cstddef>

// if we're on macos, set CACHE_LINE width to 128bytes. else keep at 64 bytes 
// ^ just picked based off of my two machines lol
#ifndef MM_CACHE_LINE
#if defined(__aarch64__)
#define MM_CACHE_LINE 128
#else
#define MM_CACHE_LINE 64
#endif
#endif

namespace mm
{
inline constexpr std::size_t kCacheLine         = MM_CACHE_LINE;
// intel loves to fetch cache line in pairs.
inline constexpr std::size_t kFalseSharingAlign = std::max<std::size_t>(kCacheLine, 128);

static_assert(std::has_single_bit(kCacheLine), "MM_CACHE_LINE must be a power of two");

// finds the next USABLE cache-aligned byte. (so {100,64} -> returns 128)
[[nodiscard]] constexpr std::size_t round_up(std::size_t bytes, std::size_t alignment) noexcept
{
    return (bytes + alignment - 1) / alignment * alignment;
}
} // namespace mm
