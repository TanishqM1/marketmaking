# C++

Language features first, then inlining, then building.

---

## Language

### `static` — three meanings
| where | means |
|---|---|
| in a class | `static constexpr int x = 0;` — belongs to the **type**, not the object. **Zero bytes** per object; the value is baked into the instructions. `CAPACITY` / `MASK` / `TICK_BITS` cost nothing. |
| at file scope | private to that file |
| inside a function | persists between calls |

A real member instead (`std::size_t capacity_ = 65536;`) costs 8 bytes in every object for a value
that never changes.

### `std::span`
Non-owning view over memory someone else owns. Just `{pointer, size}`.
- Two words, passed in registers. Zero cost vs passing ptr + len separately.
- Carries the size → bounds checks possible, and ptr/len can't drift apart.
- `.subspan(offset)` / `.first(n)` to advance. They **return a new span** — discarding the result
  is a silent no-op.
- `std::span<const std::byte>` for a receive buffer: `const` because we never write it, `std::byte`
  because it's raw bytes (not text like `char`, not numbers like `uint8_t`).

| expression | type | is |
|---|---|---|
| `&packet` | `span*` | address of the **span object**. Wrong. |
| `packet.data()` | `const std::byte*` | the pointer inside the span ✓ |
| `&packet[11]` | `const std::byte*` | pointer to byte 11 |
| `packet[11]` | `const std::byte` | the byte itself |

⚠ Gives **bounds, not lifetime**. A span over the receive buffer dies on the next `recvfrom`.

⚠ A raw `const std::byte*` carries no length — `read_be64(ptr)` can legally read 8 bytes or 2,000.
So bounds checks live at the span layer:
```
decode_packet(span)   knows the extent, checks it   <- protection HERE
  read_be64(ptr)      just an address, trusts caller
```

### Registers vs memory — when does a variable or struct actually exist in memory?
C++ has **no concept of registers**; placement is the compiler's choice. Small locals whose address
doesn't escape live in registers — almost all decode code. A small local struct gets inlined, then
**SROA** splits it into scalars: no address, no layout, no padding.

It materialises in memory only when:
- it **outlives the function** — container, member, `static`, heap ← the one that matters
- its **address escapes** to code the compiler can't see (other TU without LTO, function pointer)
- it's an **array** indexed at runtime
- it's **not inlined and >16 bytes** — arm64 returns bigger structs via a hidden pointer
- register pressure (arm64 has 31 GP registers, x86-64 ~14), `volatile`, `-O0`

**Why: the as-if rule** — the compiler preserves observable *behaviour*, not the operations you wrote.
| written | compiles to |
|---|---|
| `uint64_t raw; memcpy(&raw, p, 8);` | one `ldr`, no stack slot |
| `struct Price { int64_t v; };` | identical code to bare `int64_t` |
| returning a 7-field struct | 7 values in registers |

⚠ A stack spill is **not** a cache miss — the stack is always in L1 (~4 cycles). The access that
hurts is the order-map lookup: random, DRAM, ~200 cycles.

**Check, don't guess:** Compiler Explorer at `-O2`; `[sp, #...]` in the asm = a stack access.

The structs that **do** live in memory here get largest-first ordering and a minimised `sizeof`:
the order-map entry and the price ladders.

### Q: is struct::MessageLength stored in RAM and it needs to fetch it? or is it in a register?
Neither — it's inside the instruction. A `static constexpr` member is a name for a number; the
struct holds no data. The compiler swaps `AddOrder::length` for `36` and encodes it as an
**immediate**:
```
offset += AddOrder::length;   ->   add x0, x0, #36
```
The CPU already fetched that instruction to run it, so the 36 is free — same as typing `36`.

A **table** is different: *which* slot isn't known until the packet arrives, so it sits in memory and
costs a load: `MSG_LENGTH[type]` → `ldrb w8, [x8, w1]` (table address + type byte).

Why firms make every wire offset and length a compile-time constant: field reads fold into the
load's addressing mode (`ldur x8, [x0, #0xb]` — see Inlining).

### Q: how does MSG_LENGTH work under the hood, why is it faster than a map, and how does indexing work?
`constexpr` makes the **compiler** run the lambda: `table{}` is 256 zeros, `'A'` is just 65, so
`table['A'] = AddOrder::length` is `table[65] = 36`. The finished 256 bytes go into the binary —
nothing runs at startup. At runtime the type byte *is* the index: one `ldrb`.

| lookup (dependent, M4) | ns | does |
|---|---|---|
| `std::array` (ours) | **3.0** | key = position, one load |
| `std::unordered_map` | 9.5 | hash → bucket → pointer to a heap node → compare |
| `std::map` | 20.9 | tree: ~5 dependent pointer jumps through the heap |

Maps also heap-allocate, so they can't be `constexpr`. Firms direct-index an array whenever the key
space is small and dense (a type byte, a locate → `locate_to_book`).

**Gotcha:** cast first — `MSG_LENGTH[static_cast<std::uint8_t>(type)]`. `char` is **signed** on Apple
arm64: byte 0xC1 is −63 and indexes *before* the array. Only libc++ hardening
(`_LIBCPP_HARDENING_MODE`) or ASan catches a missing cast.

**One cache line?** In Release, slots `'A'` (65)…`'h'` (104) — all 23 real types — sit in one 128 B
line (the table starts 8 B in). Luck: Debug straddles 2. `alignas(128)` would guarantee it, but only
the cold `default:` reads the table ⚠️ not expected to be measurable.

### Struct layout: `alignof`, `sizeof`, padding, bit-fields
```
alignof(struct) = the largest alignof among its members
each member     = placed at an offset that's a multiple of its own alignment
sizeof(struct)  = rounded up to a multiple of alignof(struct)
```
Why: hardware loads a value in one access when it's naturally aligned, and `sizeof` rounds up so
`arr[1]` is aligned too. **Declare largest members first** — a `uint64_t` after a `uint8_t` inserts
7 bytes of padding.

**Bit-fields** — `std::uint32_t abs_tick : 26;` means *26 bits*, not bytes. Consecutive bit-fields
share one storage unit:
```
OrderEntry:  ref (8) | remaining (4) | abs_tick:26 side:1 occupied:1 (+4 unused bits) = 16 B
```
- Same machine code as hand-written masks (`and`, `ubfx` extract, `bfi` insert) — checked.
- ⚠ An out-of-range assignment is **silently truncated** (`abs_tick = 2²⁶` stores 0) → prove the
  range with a `static_assert`.
- ⚠ Adding `uint8_t pad[2]` after them makes the struct **24**, not 16: the bit-field word is full,
  so `pad` starts a new byte at offset 16 and the size rounds up to 8.
- Bit order is compiler-chosen — fine in memory, **never** `memcpy` one onto the wire. No pointers
  to bit-field members.

Lock layouts with `static_assert(sizeof(OrderEntry) == 16)` — a wrong size becomes a build failure.

### `auto`
Deduces the type from the initializer; still fully static typing.

| use | don't |
|---|---|
| verbose types: `auto it = map.find(ref);` | numeric literals — `auto offset = 0;` is an **`int`** → sign-compare warning against `.size()`. Use `std::size_t` |
| **preventing narrowing**: `int n = packet.size();` narrows; `auto n =` is exactly `size_t` | strong types — `Price p = read_price(msg)` documents and enforces; `auto p =` throws that away |

### `size_t` vs fixed-width
| use | for |
|---|---|
| `std::size_t` | sizes, counts, indices, memory offsets |
| `std::uint64_t` / `32` / `16` | **externally-defined** widths: wire and protocol fields |

`order_ref` is `uint64_t` (ITCH says 8 bytes, forever), not `size_t` — on a 32-bit target
`size_t` is 4 and `memcpy` reads half the field.

⚠ **Same width, different types:** here `size_t` is `unsigned long`, `uint64_t` is `unsigned long
long`. Overload resolution treats them as different. Pick by **meaning**, not width.

### Enums: a cast relabels, it doesn't translate
```cpp
enum class Side : std::uint8_t { Buy, Sell };   // Buy = 0, Sell = 1
static_cast<Side>(packet[AddOrder::side]);      // 'B' is 66 -> Side(66): legal, nameless
```
With a fixed underlying type, all 256 values are valid — enumerator names label *some* of them. So
`Side(66) == Side::Buy` is false on **every** message: every order lands on the ask side, the book
has no bids, and nothing warns. Translate explicitly instead:
```cpp
mm::Side side = mm::Side::Buy;      // defined start value — no uninitialized read
if (temp_side == 'S') { side = mm::Side::Sell; }
```
Compiles to `cmp` + `cset` (no branch). Casting works for `MsgType` only because its enumerators
*are* the wire chars (`AddOrder = 'A'`). See [decisions.md](decisions.md) — why we don't validate.

**`switch` on an enum:** with no `default:`, `-Wswitch` (in `-Wall`) warns when a named enumerator
has no `case`. A `default:` silences that. A `switch` on a plain `char` never warns.

**ASCII:** `'A'` = 65, `'B'` = 66, `'S'` = 83. A character literal *is* its code.

### Linkage: anonymous namespace
`namespace { }` → everything inside is private to that TU (internal linkage), absent from the
symbol table. The compiler knows every call site (inlines aggressively), nothing outside can call a
raw decoder and skip the bounds check, no cross-TU collisions. `static` at file scope does the same.

- ⚠ **`.cpp` only.** In a header, each including TU gets its own private copy.
- ⚠ Can't be declared in a header (two candidates → "call is ambiguous"), so tests can't reach it.
  That's why our decoders live in `namespace detail` instead — tests call them directly.
- ⚠ `using namespace itch;` ≠ `namespace itch { }` — the first only affects lookup; definitions
  stay at global scope.

Check: `nm -gU build/itch.o | c++filt`.

### Q: what do constexpr, unlikely, noexcept, maybe_unused, byteswap do?
Each is a promise or a hint to the **compiler**. None of them adds runtime work, except `byteswap`, which is a single instruction.

| | what it does | in our code | firm angle |
|---|---|---|---|
| `constexpr` | value computed at **compile time**, baked into the instructions; no memory load | every `Offsets::order_ref = 11`; `read_be64(data, 11)` folds the 11 into the load | fixed protocol facts are `constexpr`, never runtime variables |
| `[[unlikely]]` | **code layout**: the rare branch moves out of the hot path's way. Not a predictor hint; the check still runs | every bounds / length failure in `process_packet` | marks error paths in hot code. ⚠ win unmeasured here |
| `noexcept` | promises the function **never throws**, so callers skip unwind bookkeeping. Throwing anyway → `std::terminate` (program dies) | `process_packet`, the decoders, `receive()` | hot path is all `noexcept`; errors come back as `bool`. Exceptions only at startup |
| `[[maybe_unused]]` | silences the "unused variable" warning (an error under `-Werror`). **No runtime effect** | `header` / `fields` in each `case`, until the book TODOs use them | temporary. Delete it once the variable is used, or it hides a forgotten field |
| `std::byteswap` (C++23) | reverses a value's bytes (big-endian wire → little-endian CPU). One instruction: `rev` on ARM, `bswap` on x86 | inside `read_be16/32/48/64`, after `memcpy` | `memcpy` + `byteswap`, never cast a struct onto the buffer. `static_assert(endian::native == little)` guards the assumption |

**Example:** `read_be32` on wire bytes `00 12 D6 87` → `memcpy` gives `0x87D61200` on a little-endian CPU → `byteswap` → `0x0012D687` = 1234567.

**Gotcha:** `[[maybe_unused]]` also lets the optimiser **delete** the unused decode. Release-build size and timings say nothing about real decode cost until the book consumes the fields.

See also: `[[likely]]` / `[[unlikely]]` and `noexcept` below for the detail.

### `[[likely]]` / `[[unlikely]]`
Tell the compiler which branch dominates so it **lays the code out** that way: the hot path becomes
the fall-through (no taken jump) and the cold body moves to the end of the function, off the hot
path's I-cache lines.
```cpp
if (return_code <= 0) [[unlikely]] { return {}; }
return {m_buffer, static_cast<std::size_t>(return_code)};
```
- ⚠ **Not a branch-predictor hint** — the hardware predictor learns at runtime. These are static
  layout. The test itself still runs every time.
- Annotate only when you know (error paths, bounds failures, gap recovery). PGO supersedes them.

### `noexcept`, `explicit`, `const`
| | means | here |
|---|---|---|
| `noexcept` | never throws. Without it the caller emits unwinding machinery and the optimiser can't reorder across the call (across a TU it must *assume* a throw). Throwing anyway → `std::terminate` | all book/map handlers, `receive()`. The constructor *may* throw (startup) |
| `explicit` | blocks implicit conversion into the class. Without it `UDP_Receiver r = 8080;` compiles — and opens a socket | every single-argument constructor. Only for constructors / conversion operators |
| `const` member fn | "doesn't modify the object" — writes are compile errors | `best_bid()` / `best_ask()`. A `const Book&` handed to the strategy can read the touch but never move a cursor |

`const` is for correctness, **not speed**. `const` ≠ `constexpr` (computable at compile time).

### Q: shouldn't we throw an error if the value is not in the table?
Not on the hot path. `return false` = "this packet is bad, stop reading it"; the caller decides.
`[[nodiscard]]` makes ignoring it a warning. `main` prints `decode failed: bad packet (66 bytes)` and
exits 1 for now.

A `throw` costs even when nothing is thrown: the throw path calls runtime functions, so
`decode_packet` has to save its return address and registers around them. Measured: **4 extra
register saves/restores on every call, 117 → 139 instructions**, ~5 on the path that always runs.
The `bool` check in `main` is one predicted branch per packet.

Firms: hot path returns a status and **counts** bad packets, stops quoting that feed, recovers;
exceptions only at startup, where a bad config *should* throw. Ours is the crude version — #13
replaces exit-1 with count + stop quoting.

### Q: WHEN to use templates (vs a regular function)?
Use one when a value or type is **known at compile time** and knowing it makes the code safer or
faster. A template isn't fast by itself: it hands the compiler facts, and the compiler turns facts
into cheaper code. Function is *generated* at compile time, still *runs* at runtime.

| Use a template when… | Example (ours) | Gain |
|---|---|---|
| the language needs a compile-time size | `prefault_stack<BYTES>`: stack arrays need a constant size | it compiles at all (a runtime size is a non-standard VLA / `alloca`) |
| a size/constant feeds hot math | `SpscRing<T, N>`, N a power of 2 | `i & (N-1)` = 1 instr, vs `i % size` = load + `udiv` (⚠️ ~7–12+ cycles) |
| the choice is fixed per binary | `run_loop<Transport>` vs `virtual receive()` | direct call → **inlines**; virtual = vtable load + indirect call, no inlining |
| a flag picks a code path | `update_book<Side>` + `if constexpr` | branch removed entirely |
| same code for many types | `read_be<T>` vs `read_be16/32/64` | no copy-paste; **same speed** |
| types must not mix | `StrongInt<PriceTag>`, `<QtyTag>` | swapped args won't compile; **same speed** |

**Don't** use one when the value is only known at runtime (config file, user input): `HugePageRegion`
takes `size` normally because `mmap` accepts a runtime size and `HOT_REGION_SIZE` will come from config.

**Cost:** slower compiles, one copy per type/size used (code bloat → i-cache), ugly errors, body
must live in the header.

**Firms:** HFT C++ uses templates heavily to move decisions off the hot path: no virtual calls,
constant sizes, no runtime branches on things fixed at startup. Specific firms' code isn't public.

**Gotcha:** the speed win is only real if the value would otherwise be read at runtime. Measure
(e.g. `%` vs `&` in the ring benchmark, #40) before claiming it.

---

## Inlining

### What it does
Pastes the callee's machine code at the call site. Removes the call overhead and — more importantly
— the **optimisation barrier** a call creates.

`read_be64(packet, AddOrder::order_ref)` where `order_ref` is `constexpr 11`:
```
NOT inlined                          INLINED
  mov  w1, #0xb     <- pass 11         ldur x8, [x0, #0xb]   <- 11 is an immediate
  b    read_be64                       rev  x0, x8
    ldr x8, [x0, x1] <- reg offset      ret
    rev x0, x8
    ret
5 instructions, 2 branches           3 instructions, 0 branches
```
The offset folds into the addressing mode — *that's* what makes `constexpr` offsets pay off.
Calling a small function from another is free once inlined.

### Q: sometimes we have implementation directly in the .hpp file. is this a design decision or what?
Yes, a standing rule: **hot path → `.hpp`, startup → `.cpp`**, because **the compiler can only
inline code it can see.** Inlining needs the **body** in the caller's TU. `#include` pastes the header in, so a body in the `.hpp` is visible everywhere; a body
in a `.cpp` is a promise → a real call.

| code | goes in | why | mm_linux examples |
|---|---|---|---|
| hot — every packet / message / field | `.hpp`, inside the class | inlined: no call, fields stay in registers | ring `spsc_*`, `OrderMap::insert/find/erase/home`, `Market::order_map`, itch `read_be*` |
| trivial getters | `.hpp` | free once inlined | `slot_count()`, `remaining()` |
| templates | `.hpp` (**required**) | the body is instantiated where it's used | `prefault_stack<BYTES>` |
| cold — startup, error reporting | `.cpp` | call cost irrelevant; keeps headers and I-cache lean | every constructor (`PacketRing`, `OrderMap`, `Market`, `HugePageRegion`, `HugepageAllocator`), `lock_all_memory`, `pin_current_thread` |

**Why not everything in headers:** every `.cpp` that includes the header recompiles on any change
(slower builds), and startup code (`std::to_string`, exception messages, syscalls) gains nothing
from inlining.

⚠ **The `inline` keyword doesn't request inlining.** It's an ODR exemption letting a definition
appear in many TUs (i.e. live in a header). Member functions defined inside a class are implicitly
`inline`. The optimiser decides separately.

⚠ Visible ≠ inlined. `[[gnu::always_inline]]` forces, `[[gnu::noinline]]` / `[[gnu::cold]]`
prevents — use only after measuring. LTO also inlines across `.cpp`s, but only in builds with the
flag, so firms keep hot code header-only regardless ⚠️.

### Inlining is a cache budget
| | |
|---|---|
| **always inline** | leaf functions smaller than their own call sequence (`read_be16` = 1 load + 1 `rev`). 2 instructions × 6 call sites = 12, vs a function + 6 calls ≈ 30 — the binary gets *smaller* |
| **verify** | big bodies, e.g. whole decoders in one `switch`. Inlined copies grow the hot loop; if it stops fitting L1i you pay misses on the exact path you sped up |

```sh
clang++ -O2 -Rpass=inline -Rpass-missed=inline -c codec/itch.cpp
```
Shows what was inlined and what was **declined**, with reasons. Release only — `-O0` inlines
nothing. In a disassembly, `bl <name>` = a real call. See [hardware.md](hardware.md) — code layout.

---

## Build & toolchain

### TU (translation unit)
One `.cpp` plus everything it `#include`s — compiled **completely alone**. A **TU boundary** is where
the compiler loses visibility. Which is why headers exist, why a `.cpp` body can't be inlined into
another TU, why `inline` exists, and why an anonymous namespace is per-TU.

Our loop pays for two boundaries per packet — `receiver.receive()` (`libmm_transport.a`) and
`decode_packet()` (`libmm_codec.a`) are opaque calls, and `main` re-tests `packet.empty()` because
it can't see that `receive()` already decided.

### LTO (Link Time Optimization)
Each `.o` stores a half-compiled form; the optimiser sees all of them at **link** time and can
inline across files. Doesn't weaken layering — sources, headers and the CMake graph are untouched.
```cmake
set_property(TARGET trading_system mm_transport mm_codec
             PROPERTY INTERPROCEDURAL_OPTIMIZATION_RELEASE TRUE)
```
Release only (slow builds, harder debugging). Verify: `ninja -C build-release -t commands | grep flto`.

### `-DNDEBUG`
Makes `assert()` compile to nothing. Overriding `CMAKE_CXX_FLAGS_RELEASE` drops CMake's default
`-DNDEBUG` — put it back, or every assert stays live in the build you measure latency in.

### Builds
```sh
cmake -S . -B build -G Ninja -DCMAKE_BUILD_TYPE=Debug             # -O0 -g + sanitizers
cmake -S . -B build-release -G Ninja -DCMAKE_BUILD_TYPE=Release   # -O2 -g -march=native -DNDEBUG
cmake --build build --target test_book test_order_map test_codec  # tests are EXCLUDE_FROM_ALL
ctest --test-dir build --output-on-failure
```
- **Latency numbers only from Release.**
- ⚠ Test targets are `EXCLUDE_FROM_ALL` — build them **by name** before `ctest`, or it runs stale
  binaries and "passes".
- macOS: LeakSanitizer is unsupported on arm64 (`leaks --atExit -- ./binary` instead). ASan runs can
  hang here — use `-DMM_SANITIZE=OFF` / UBSan, or `ASAN_OPTIONS=symbolize=0`.
