# HFT Systems

How a tier-1 firm lays out machines, cores and processes — then how this project maps onto that.
General practice from public sources (talks, vendor docs, job posts); specific firms' stacks aren't
public, so read this as "a firm of that class."

---

## How firms build it

### What's parallel, and what can't be
**The parallelism axis is SYMBOLS, never messages.** Decoding one packet is strictly sequential
(every E/C/X/D/U depends on an earlier A via the order map), and one symbol's book must apply
messages in sequence order.

What *can* run in parallel, each usually pinned to its own core:
```
one feed handler per venue/channel     sharding by symbol group (core N owns symbols N*k..N*k+k)
A/B arbitration                        strategy, order entry (TX), logging / telemetry
```
Connected by **SPSC (single-producer single-consumer) lock-free rings** — no locks on the hot path.

### Two architectures; market makers usually pick shard-per-core
```
pipelined:       core0 decode -> ring -> core1 book -> ring -> core2 strategy
                 every handoff is a cross-core transfer (~50-100 cycles per line)
shard-per-core:  core0 does decode + book + strategy for symbols A-F; core1 for G-M
                 no handoffs at all -- the whole pipeline is core-local
```
**It also wins on cache privacy:** L1 and (on most Xeons) L2 are private per core, L3 is shared. A
shard's working set lives in its own core's L1/L2 and nothing else evicts it.

### Sharding exists to make the working set fit
```
8000 symbols, ~4M live orders x 16 B = 64 MB    -> fits in NO cache
```
- **Filter to subscribed symbols** — trading 50 names means ignoring 7,950; ~20k live orders =
  320 KB. A `locate -> book` table with a "not traded" sentinel is a cache-residency tool as much as
  a CPU one: unwanted symbols never touch the map.
- **Shard by symbol across cores** — each core's map is a fraction of the total.

Not a throughput decision. A realistic per-core budget for a 50-symbol market maker is **a few MB**.

### Q: if we scale it up, what is faster? what's the fastest way at a firm's level (asymptotic speed)?
Handler vs direct routing: both **O(1) per message** (one locate lookup, one book call), equal at
every size. What grew was the **constant**, and the constant is memory. 2M messages, M4:

| books | book memory | handler | direct (ours) | decode only |
|---|---|---|---|---|
| 100 | 3 MB | 17.10 ns | 17.26 | 4.1 |
| 1,000 | 32 MB | 17.22 | 17.35 | 4.1 |
| 4,000 | 129 MB | 22.77 | 23.16 | 4.1 |
| 8,000 | 259 MB | 28.49 | 28.62 | 4.1 |

+67% with the same Big-O: at 8,000 books the touched lines don't fit in cache, so each message waits
on DRAM. On a hot path that's already all O(1), **Big-O rarely decides — cache misses do**. An O(1)
lookup that misses (~100 ns ⚠️) loses to an O(log n) search in L1 (~1 ns).

What firms do about the constant: **shard by symbol across cores** (each slice fits → the 17 ns row
on every core, one order map per core); **prefetch** message i+1's book line and map slot while
handling i; **hugepages** (#24); judge on **p99/p99.9**, where misses show up as spikes.

**Gotcha:** the test spread traffic evenly (worst case) and reached only ~100k live orders; real
feeds are lopsided ⚠️ and peak higher (#30). Sharding is deferred here — too early.

### Why not one machine per stock?
Cost, correlation, and no benefit for most names. Firms **shard by core, not by box**: correlated
symbols share a machine, the biggest names get a dedicated core, the long tail packs many per core.
| reason | |
|---|---|
| cost | ~10,000 US symbols × colo rack space/power = millions/month |
| correlation | MSFT's quote depends on AAPL/NVDA/QQQ. Cross-box hop **~1–2 µs**; cross-core on one socket **tens of ns** |
| ingest | feeds are multicast per *channel* (many symbols), so every box still parses the whole channel |
| volume | most symbols are quiet; one core handles hundreds sequentially |
> ⚠️ "some firms give SPY/AAPL their own server" — plausible, not confirmed.

### Standard operational setup (all Linux)
```
isolcpus / cset      nothing else is ever scheduled on the trading core
IRQ affinity         the NIC interrupt lands on the receive thread's core
NUMA placement       the NIC hangs off ONE socket; wrong socket = every packet crosses
                     UPI / Infinity Fabric. MATTERS MORE THAN ANY CACHE TUNING.
hugepages            far fewer TLB entries for big tables (hardware.md)
mlock / mlockall     pin pages in RAM; a page fault on the hot path is MILLISECONDS
busy-poll            never sleep; burn a core so the thread is awake when a packet lands
Intel CAT            reserve L3 ways so a noisy neighbour can't evict you
cache warming        background loop touching hot structures during quiet periods
PGO / BOLT           some firms; measured branch frequencies beat hand annotation
```
At the extreme end, **FPGA NICs** do the decode — sometimes the trading decision — in hardware and
emit the order without touching a CPU core. Software handles everything that tolerates
microseconds: book building for slower strategies, risk, position, logging.

### Dynamic memory: only off the hot path
The line is **which path**, not latency vs throughput: the tick-to-trade thread never allocates
after startup; everything else may.
| where | allocate? | why |
|---|---|---|
| startup (even on the hot thread) | yes | size once, warm, `mlock` |
| tick-to-trade thread, after start | **never** | judged on **worst case** (p99.9) |
| pricing model / params | yes, **off** the hot path | publish into a preallocated table the hot path reads |
| research / backtests | yes | dev speed wins (still avoid it in inner loops) |

malloc's fast path is ~tens of ns, but an `mmap` / first-touch page fault is ~µs and lock contention
is unbounded. Firms use fixed arrays, object pools and rings; some count `malloc` calls during a
replay test and fail the run if it isn't 0 ⚠️.

### What's engineered vs what's measured
```
engineered:  structure sizes, memory layout, sharding, core/IRQ affinity, NUMA, hugepages
measured:    L1/L2/L3 miss rates, p50/p99/p99.9/max per stage, tracked PER BUILD
NOT mapped:  actual cache contents. Nobody knows or controls which line holds what.
```
Much of it is **empirical** — change one thing, measure p99.9, keep or revert.
| tradeoff firms make | |
|---|---|
| bigger table | shorter probes, worse cache residency — past a point every lookup is DRAM anyway |
| predictability over average speed | plain linear probing is common *because* it's predictable |
| burn a core busy-polling | a core is cheap, microseconds of jitter are not |
| memory for alignment padding | a little more memory beats a doubled cache miss |
| trust exchange fields, validate framing | per-field checks cost latency on every message for errors that don't happen; gaps and framing are what actually go wrong |

⚠ Firms vary enormously in rigour, and a lot of HFT advice is cargo-culted rather than measured.
Research/backtesting runs on **separate hosts**, so it can't compete for cache, cores or PCIe.

### The three HFT tricks are the same idea
| | the standard way | what we do | what changed |
|---|---|---|---|
| **kernel bypass** | syscall + copy through the stack | NIC DMAs into our memory, we poll | removed a layer of indirection |
| **ring buffer** | allocate per message | fixed slots, reused | removed allocation |
| **flat map** | buckets of linked nodes | one array, index arithmetic | removed pointer chasing |

Each trades generality for **knowing something about our data**: packets are fixed-size and
transient, refs are sequential, prices are dense ticks. **The question isn't "what's the fast data
structure?" — it's "what do I know about my data that `std::unordered_map` isn't allowed to assume?"**

---

## This project

### End-to-end structure, and what this machine limits
A closed loop for **one symbol** first: data in → book → quote → order out → fills → position → next
quote. The exchange is a stub (ITCH replay + a gateway that acks/fills by a dumb rule).
```
UDP ITCH -> MoldUDP64 session (seq/gaps/A-B) -> parse -> dispatch (stock_locate) -> book
book -> strategy (stub) -> OMS -> risk (2-3 checks) -> SBE encode -> TCP order entry
TCP exec reports (ack/fill/reject) -> parse -> OMS -> position -> strategy
```
| limitation here (M4 MacBook, macOS) | industry (x86 Xeon/EPYC, Linux) |
|---|---|
| no kernel bypass, sockets only | NIC DMAs into user memory (DPDK / ef_vi / Onload) |
| no core pinning/isolation, CAT, DDIO, hugepages | `isolcpus`, IRQ affinity, CAT, DDIO, hugepages |
| no sharding yet | shard symbols across cores, correlated names together |
| 128 B lines, 16 MB L2 shared per cluster | 64 B lines, ~1–2 MB L2 **per core** → our 64 MB map is L3/DRAM either way |
| latency numbers are macOS-socket numbers | tuned bypass, tick-to-trade ~1–5 µs (FPGA ~10s–100s ns) |
| P&L meaningless (replay doesn't react, fake fills) | real matching, queue position modelled |

**What it does prove:** book correctness vs a real ITCH day, the full order lifecycle, and a
per-stage latency breakdown — quote these as *relative*, not absolute. Keep OS code behind
`transport/` and no globals in the book, so Linux/bypass/sharding later is a swap, not a redesign.

### Folders
```
types/       Price, Qty, Side — vocabulary, no wire knowledge, compiles alone
codec/       ITCH offsets + decoders — all inbound wire knowledge (SBE later)
state/       order map + book (ladders, bitmaps, best bid/ask) — the market state
transport/   UDP socket, busy-poll receive (MoldUDP64 later)
session/     sequence numbers, gap detection — not started
app/         startup (config + R messages -> books, locate_to_book), then the main loop
test/        mirrors the source tree
```
Rule: `codec/` may include `state/` — `decode_packet` calls the books directly (option B,
[decisions.md](decisions.md)). `state/` never includes `codec/`. `exchange/` shares no code at all.

### Where the order map lives
**One order map for every symbol**, a member of `Market` — not inside `Book`. ITCH refs are unique
across the feed, and every message carries `stock_locate`, so the ref finds the order and the locate
finds the book.
```
Market
 ├─ orders           OrderMap, 2²² = 4,194,304 × 16 B = 64 MB, keyed by ref   ← every symbol's orders
 ├─ locate_to_book   uint16_t[65536] = 128 KB, locate → book index
 └─ books            vector<Book>, 34,048 B each, back to back
                      ├─ bids_/asks_  4,097 × 4 B each, alignas(128) ≈ 32 KB
                      ├─ bid/ask bitmaps  64 words each = 1 KB
                      └─ best_bid_ / best_ask_ cursors, low_

E locate 14, ref 9001, qty 100  →  books[locate_to_book[14]].execute(orders, 9001, 100)
```
`Book`'s handlers take the map as their first argument (`OrderMap&`); `Book` holds only the ladder.
1,000 books ≈ 34 MB instead of ~1 GB. 2²² slots hold the public full-market peak (~1.93M live
orders) at 0.46 load. `Market` is ~65 MB → `static` in `main` (a 64 MB stack local segfaults before
`main`'s first line: exit 139). Its constructor zero-fills the map, so all pages are faulted in at
startup — measured RSS 65.5 MB before the first R. Tests build `Market` on the heap and use `static`
maps. ⚠️ the pre-touch is implicit (the zero-fill); firms make it explicit with `mlock` — #24.

### Q: the architecture of book + map (mm_linux, minimal book, 2026-12-11)
The section above is the old_m4 design. In mm_linux, `Market` holds only the locate table and the
books. Each `Book` owns its own order map + order records, price ladder and bitmaps, all carved
from the hugepage once at startup and never grown. Designed for real ITCH data: refs are only unique
per day (the spec dropped "increasing" on 2009-02-03), so a hash map, not `orders[ref]`.
```
Market (book/market.*)
 ├─ m_locate_to_index  uint16[65,536] = 128 KB    locate → book index, or NOT_TRADED (0xFFFF) → skip
 └─ m_books            [ Book 0 | Book 1 | ... ]   one per traded stock, cache-line aligned

Book (book/book.*), one per stock, sized from its StockConfig {locate, close, tick, levels, max_orders}:
 ├─ m_ref_to_slot      order map: ref (u64) → slot. Fibonacci hash, linear probe, backward-shift delete,
 │                     capacity = pow2 ≥ 2 × max_orders → load ≤ 0.5      (book/order_map.*)
 ├─ m_orders           order records: OrderEntry[max_orders], one slot per live order
 ├─ m_next_free_slot   head of the free chain (empty slots, LIFO)
 ├─ m_levels           price ladder: Level[L] per side, window [level_zero_price, + L·tick) ≈ 0 – 2×close
 ├─ m_nonempty_levels  per side: 1 bit per level (does it hold orders?), scanned a word at a time
 └─ m_best_level       cached best level per side, so best_bid() / best_ask() = one read

MapEntry   (16 B): ref u64 | slot u32 | pad
OrderEntry (16 B): remaining:31 side:1 | price | prev slot | next slot
Level      (16 B): qty | count | head slot | tail slot

level FIFO (time priority):  head → [slot 7: 100] ⇄ [slot 2: 200] ⇄ [slot 9: 50] ← tail
price → level: x = price − level_zero_price; level = (x · magic) >> shift   (no divide)
```

**Three parts, three questions.** "Order book" = the whole `Book`.

| Part | Member | Holds | Answers |
|---|---|---|---|
| order map | `m_ref_to_slot` | ref → slot, nothing else | where is order 12345? |
| order records | `m_orders` | shares left, side, price, prev / next in line | what is this order? |
| price ladder | `m_levels` + bitmap + best | per price: total qty, order count, first / last in line | what rests at $10.00? |

**Why map and records are split:** backward-shift delete *moves* map entries. Orders point at each
other by slot (prev / next = place in line), so they must never move. The map only stores slot
numbers, so it can shuffle freely. Refs are huge (e.g. 9,837,201,554), so they can't index a small
array directly: the map translates ref → small slot.

**Free chain** = singly linked list of the empty slots, threaded through their own `next` field
(intrusive: no extra memory; slot numbers not pointers, so `OrderEntry` stays 16 B). Startup chains
every slot 0 → 1 → … → NO_SLOT. `add` pops the head, `remove` pushes the freed slot back on the head.
Every empty slot is on it exactly once, so nothing is lost or handed out twice. Freed slots aren't
zeroed (the next add overwrites them). Not lazy deletion: no tombstones, no cleanup sweep.
```
start: 0 → 1 → 2 → 3   add A (slot 0): 1 → 2 → 3   remove A: 0 → 2 → 3   add C: reuses slot 0
```

**Best + bitmap:** the strategy reads the best bid / ask after nearly every message, so it's cached.
`add` can only improve it (`becomes_best`: at or better than the cached best → take it). `remove` can only
worsen it (`was_best` and the level emptied → bitmap scan for the next non-empty level, 64 per word).
The bitmap bit is set when a level's `count` goes 0 → 1 and cleared when it goes back to 0.

| ITCH | Book call | what happens |
|---|---|---|
| A / F | `add` | map insert, pop a free slot, append at the level's tail, set its bit if new, maybe move best |
| E / C / X | `reduce` | shrink `remaining` + the level's qty in place (keeps its place in line); all shares gone → remove |
| D | `remove` | map erase, unlink prev/next, slot back on the free chain; level empty → clear bit; was best → bitmap scan |
| U | `replace` | remove old ref, add new ref at the **back**, same side |

They return nothing for now. `BookUpdate{top_changed}` ("the best price, or its qty / count, may have
changed", so the strategy only reruns when the top moved) comes back with #47. A crossed or locked
book is allowed (halts can do that).

**Minimal book = trusts every message.** Known ref, new ref unique, price in the window and on the
tick, a free slot. Anything else is UB (unknown ref → `find` returns null → `(*found).slot` crashes).
A firm checks, counts and skips; it never crashes. Cut, tracked in #50:
bad-input checks + counters, the cold overflow store (off-window / off-tick prices), `clear()`,
`crossed()`, the two-level bitmap.

**Why this shape (what a firm optimises):**
- **Real data first.** Refs aren't promised dense or increasing, so a hash map, not `orders[ref]`.
- **Size to what we trade.** The order map + records scale with *our* stock's live orders, not the whole
  market's refs, so the hot set stays small. Freed slots are reused first, while still cached.
- **Count dependent loads.** E = `book(locate)` → order map probe → order record → level. One more load
  than the flat array; ⚠️ the p99 cost is unmeasured (#49 benchmarks it, incl. price + side in the pad).
- **One hot thread** runs every book plus the strategy: no locks, no padding against false sharing.

**Example:** `E locate 1, ref 42, 30 shares` → `book(1)` = `table[1]` = 0 → `&m_books[0]` →
`m_ref_to_slot.find(42)` = slot 17 → `m_orders[17]` has price $150.00 → level 15,000 → qty −30, remaining −30.

**Gotchas:**
- Not wired yet: the hot loop decodes but never calls the books (#47).
- The one-level scan has no bound: 131,072 levels = 2,048 words a side. p99 risk until #50.
- Sizes (`levels`, `max_orders`) are placeholders until a real day is measured (#49).

See also: [data_structures.md](data_structures.md), our 4 options for ref → order.

### Q: this whole word logic i dont know how it works (the book's bitmap)
The book keeps one bit per price level per side (1 = has orders). The bits are packed 64 to a
`uint64_t` ("word"), so the CPU can check 64 prices at once. It's used for one thing: finding the
next best price when the best level empties.

```
word 0 = levels 0–63, word 1 = levels 64–127, ...
level L → word L / 64 (L >> 6), bit L % 64 (L & 63)        level 100 = word 1, bit 36
mark_nonempty: word |= 1 << bit        mark_empty: word &= ~(1 << bit)
m_bitmap_words = levels / 64            (131,072 levels → 2,048 words = 16 KB per side)
```

Next best **bid** (`highest_nonempty_at_or_below(from)`, from = the old best):
1. go to `from`'s word, zero the bits above `from` (higher prices aren't candidates).
2. word == 0 → all 64 empty → step **down** a word. Out of words → `NO_LEVEL` (no bids left).
3. first non-zero word: `countl_zero` (zeros above the highest 1, one instruction: `clz` / `lzcnt`,
   ~1–3 cycles) → highest 1 = bit `63 − count`. Answer = `word × 64 + bit`.

**Ask** = mirror image: keep bits at or above `from`, step **up**, `countr_zero` → lowest 1.

**Why a firm does it:** 16 KB per side stays in L1; a gap of 640 empty prices = ~10 steps, not
640. It's a linear search over words, not SIMD: one normal 64-bit register (bit-parallelism).

**Example:** from = 100, bids at 98 and 50 → word 1 trimmed to levels 64–100 has bit 34 → 64 + 34
= **98**. Without 98: word 1 = 0 → word 0 → bit 50 → **50**.

**Gotcha:** the loop has no upper bound. A nearly empty side can walk all 2,048 words = p99 tail.
Fix: a second small bitmap of non-zero words (two-level bitmap, #50).

> ⚠️ verify: the cycle counts are from instruction tables (Agner Fog), not measured; on x86 `lzcnt`
> needs `-march=native` / `-mlzcnt`, otherwise the compiler emits `bsr` + a zero check.

See also: [data_structures.md](data_structures.md) — the order map's hashing and probing.

### Startup: config + R messages → books
`app/startup.*` + `app/main.cpp`. Everything before the hot loop. It runs once, before trading, so
it may allocate, throw, and use `std::map`. The hot path only ever touches `locate_to_book`,
`books` and `orders`.

**Why two sources.** Nasdaq assigns locates **fresh every day**, so a config can't hold them. The
config holds `TICKER,prev_close`; the feed's R messages (Stock Directory) say "AAPL is locate 14
today". Firms do the same: a securities master holds instruments, and each venue's IDs are bound to
them at start of day.

```
main
 ├─ std::ifstream config_file{argv[1]}   can't open → "cannot open config", exit 1
 ├─ static Market market;           constructor: locate_to_book = all NOT_TRADED, orders zero-filled
 ├─ UDP_Receiver receiver{8080}     bind BEFORE the feed starts — UDP drops anything sent earlier
 ├─ try { load_config, run_startup }  any throw → "startup failed: <why>", exit 1
 ├─ load_config(market, config_file)
 │                                  per line "AAPL,175.23": skip blank / #; bad line → throw "config line N: bad entry \"<line>\"",
 │                                  pad ticker to 8 ("AAPL    "), dollars → 1752300,
 │                                  config[ticker] = {prev_close, NOT_TRADED}
 │                                  end: books.reserve(config.size())
 ├─ run_startup(market, receiver)   busy-poll receive() → handle_startup_packet until it says done
 │    ├─ handle_startup_packet      one datagram:
 │    │    while next_r_message     codec/: R at offset? decode it, offset += 39
 │    │        bind_r_message       app/: not in config → skip; ticker or locate already bound → throw; else
 │    │                               books.emplace_back(prev_close),
 │    │                               locate_to_book[locate] = i, config[ticker].book = i
 │    │    then: no R seen yet → drop it | all R → keep reading | else leftover = rest → done
 │    └─ report_missing_tickers     every config ticker that got no R → stderr
 ├─ decode_packet(market.leftover)  the first orders after the last R
 └─ hot loop
```

| `Market` field | what | hot path? |
|---|---|---|
| `config` | `std::map` ticker → `{prev_close, book}` | **no** — a tree, ~10 pointer chases per `find`; startup only |
| `books` | `std::vector<Book>`, reserved once, never grows | **yes** — the actual work |
| `orders` | one `OrderMap` for every symbol, ref → order | **yes** — one lookup per message |
| `locate_to_book` | `std::array<uint16_t, 65536>`, locate → book index | **yes** — one 2 B load |
| `leftover` | view of the rest of the datagram that ended startup | once, right after startup |
| `seen_r_message` | has the R burst started yet? | no |

**Why these structures:**
- **`locate_to_book` is a flat array, not a hash map.** The locate *is* the index: no hash, no
  probe, and no bounds check (a `uint16_t` can't exceed 65,535). `uint16_t` entries = 128 KB, 64
  per line; `Book*` would be 512 KB for the same one load (asm checked: `ldrh` + `umaddl`).
- **`books` is a vector, not an array,** because the count is only known at runtime, from the
  config. Indexing it is the same address math as an array. `reserve(n)` gives exactly `n`
  (checked: `reserve(1000)` → 1000; 1001 `push_back`s with no reserve → 1024) and each ticker gets
  at most one book, so it never reallocates and books never move. Reserved-but-unused slots are
  address space only — the OS backs a page with RAM on first write.

**Example:** config AAPL / MSFT / TSLA. Datagrams `[S]` → dropped; `[R AAPL 14 | R ZZZZ 7]` → AAPL
= book 0, `[14] = 0`, ZZZZ not in config; `[R MSFT 22 | A | E]` → MSFT = book 1, `[22] = 1`,
leftover = `[A | E]`. TSLA never got an R → reported.

**Gotchas:**
- `leftover` points into the receive buffer — decode it before the next `receive()`.
- An R **after** startup is skipped by its length (R isn't in `MsgType`) → that symbol never gets
  a book — see the Assumptions in [decisions.md](decisions.md).
- The hot path gets only `books` (as a `std::span`, which can't grow), `locate_to_book` and
  `orders` — never `config`. So it *can't* touch the `std::map` or resize the vector.

### What lives in memory, and why
| | size | notes |
|---|---|---|
| receive buffer | 64 KB alloc, **~1.4 KB hot** | holds one datagram; ~11 lines, permanently hot |
| decode locals | **0** | SROA keeps the `Fields` structs in registers |
| **order map** (one, shared) | **64 MB** (2²² slots) | the only random-access structure → **the only real miss source** |
| ladders (per book) | ~33 KB (`sizeof(Book)` = 34,048) | sequential near the touch, stays hot |
| bitmaps (per book) | 1 KB | scanned only when the best level empties |
| the code | tens of KB | competes for L1i, and with data in the unified L2 |

Order maps scale with **live orders**; ladders scale with **symbols × window** (4,096 ticks × 2 sides
× 4 B × 500 books ≈ 16 MB). Everything except the order map is tiny, sequential or heavily reused,
which is why the map gets all the layout attention (entry size, alignment, prefetch, hugepages).

**Later phases add:** our own open-orders map (tens of quotes — separate from the market's, needed to
cancel and to recognise our own fills), a log ring (could be MBs — size it deliberately), sequence /
session state, position / PnL, strategy state, risk limits, an SBE TX buffer, and a TCP accumulation
buffer (order entry is a stream).

### Q: the core layout diagram (single strategy, one hot core end to end)
One pinned, spinning core runs the whole tick-to-trade path to completion. Every other core does side
work and talks to core 1 only through SPSC rings or atomics. Decided 2026-12-04.

```
                         ┌──────────────────────── core 1 (hot, pinned, spinning) ────────────────────────┐
fake NIC (core 5) ──SPSC─▶ read frame → parse ITCH → update book → strategy → pre-trade risk → send order │
                         └──────────┬──────────────────────────────┬──────────────────────────▲─────────┘
                                    │ SPSC                         │ SPSC                     │ atomic swap
                                    ▼                              ▼                          │
                          core 2: logging/telemetry        core 3: PnL / post-trade     core 4: parameters
```

| Arrow | Carries | Why this shape |
|---|---|---|
| fake NIC → core 1 (SPSC, #40) | packet frames | stands in for the NIC; with AF_XDP, core 1 reads the real NIC ring the same way |
| core 1 → core 2 (SPSC) | log / telemetry records | its own ring, so a slow logger only fills its own ring |
| core 1 → core 3 (SPSC) | **copies** of fills, acks | core 1 keeps live positions (risk needs them *now*); core 3 does PnL, reconciliation |
| core 4 → core 1 (atomic swap) | pointer to a full parameter set | write the whole new set into a preallocated slot, then publish one pointer (release / acquire), so there are no torn reads |

Core 0 = OS + interrupts. Kill switch = one atomic bool core 1 checks every loop.

**Firms:** one hot thread from packet to order is the textbook low-latency shape: no cross-core
hand-off mid-path, and the whole path stays in one core's caches. **The producer never waits on a
consumer.** One SPSC per consumer, not a shared SPMC, so nothing slow can stall core 1.
> ⚠️ specific firms' layouts aren't public

**Gotcha:** "own core" = own **thread**, **pinned** (affinity, #44) + **isolated** (#35, PC only). The VM
can pin but not truly isolate. Multi-strategy fan-out is out of scope (options: broadcast SPMC, SPSC per
strategy, seqlock-shared book, per-core feed handler, several strategies on core 1).
