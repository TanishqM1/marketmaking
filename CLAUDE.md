# marketmaking

A mock exchange plus a low-latency trading system in C++23 on Linux, built the way a tier-1 HFT firm would build it. It's a learning project: the owner is an incoming SWE intern at a market maker.

## Layout
- `mm_linux/`: the project. All new code goes here.
- `notes/`: the owner's notes. Don't edit them unless asked.
- `old_m4/`: the retired macOS/ITCH project. Read-only reference. Never modify it, and don't copy its structure by default.

## System
- **Exchange side:** matching engine, UDP multicast market data publisher (A and B feeds), TCP order entry server.
- **Firm side:** ITCH 5.0 market data parser with A/B arbitration → market data book → market-making strategy → pre-trade risk → order entry over TCP.
- **Inbound market data is ITCH.** The outbound order-entry protocol is undecided; ask before choosing.
- **Order flow:** test files until the very end. The synthetic market (simulated participants) is out of scope until then.
- **Later:** AF_XDP kernel bypass on the market data path; tick-to-trade latency percentiles.
- **Reference architecture:** "Inside a Real High-Frequency Trading System | HFT Architecture" (youtube.com/watch?v=iwRaNYa8yTw). It covers multicast with kernel bypass, A/B feeds, an in-memory book, tick-to-trade, pre-trade risk, and post-trade monitoring.
- **Skipped entirely:** FPGA and hardware timestamping. They aren't even TODOs.

## Machines
- **Mac M4:** Lima VM `mm` (Ubuntu 24.04 ARM64, Apple Virtualization; `mm_linux/scripts/lima.yaml`). The repo is mounted at the same path. VS Code Remote-SSH host: `lima-mm`. Toolchain: `mm_linux/scripts/setup_ubuntu.sh`, which is reused on the PC. Correctness.
- **Windows PC:** dual-booted into native x86-64 Linux, not WSL2. Performance.
- One repo and one CMake build. Binaries are compiled per machine. Linux-only, with no native macOS or Windows builds.
- VM latency numbers aren't meaningful. Compare relative changes only.

## Phases
1. **Mac:** ITCH codec + round-trip tests; matching engine; MD book + reference book with differential tests; UDP multicast; TCP order entry; strategy, risk, PnL; SPSC queues; `steady_clock` latency. Unit, stress, TSan and ASan/UBSan.
2. **Mac:** simulated NIC descriptor ring, then AF_XDP on a veth pair between the `exch` and `firm` netns (copy mode).
3. **PC:** AF_XDP zero-copy, 1 GB hugepages, core isolation, full `perf`, rdtsc, SIMD only where profiling says so.
4. **Optional:** a rented Xeon or dual-socket box for CAT, DDIO and NUMA.

## Engineering rules
- **Hot path:** no allocation after startup; no locks, syscalls, exceptions or blocking; run-to-completion; cache-friendly layout; integer prices.
- **Memory ordering:** write to the C++ memory model with explicit acquire/release. Never rely on x86 ordering. Reason about every atomic; TSan plus ARM stress tests.
- **Platform wrappers:** everything platform-specific goes behind a wrapper or compile-time switch:
  - `kCacheLine` (128 on `__aarch64__`, 64 otherwise; CMake-overridable);
  - `cpu_relax()` (`_mm_pause` / `yield`);
  - the timer (`steady_clock` now);
  - transport.
- **Transport interface:** kernel UDP socket → simulated NIC → AF_XDP.
- **Config-driven:** ring sizes, core ids, NUMA node, hugepage use.
- **Simple first:** clear code first; optimize when a benchmark says so. No speculative abstractions; the transport interface is the deliberate exception.

## TODOs and issues
Anything that can't be done now gets an explicit `TODO` (in docs, or at the code site, never stubbed code) **and** a GitHub issue. Hardware-dependent features are the usual case: zero-copy AF_XDP, DDIO/CAT, real NUMA, rdtsc. Issues carry the `todo` label; #32–#39 are the first batch.

Known tech debt that is doable now but deferred on purpose also gets an issue, labelled `debt` (#40–#44), grouped so related work sits together. GitHub issues are used only for these two kinds. Never write "closes #N"; the owner closes issues.

## Working with the owner
- **You write the code; the owner reviews it.** Before writing, explain the design options and tradeoffs and let them choose. Ask before architectural decisions, and highlight every design choice you made. Leave changes unstaged for review.
- **Frame everything as a tier-1 HFT firm would:** what they build, measure and accept, and what they'd never ship. Be honest that specific firms' stacks aren't public.
- **Explain terms:** the owner is new to C++, so gloss every keyword, stdlib name and acronym inline on first use.
- **Answer style:** short and concise, with concrete examples. Never claim an unmeasured win; mark unverified claims ⚠️.
- **VM tasks:** give the exact commands and what to check.
- **Code style:** `(*p).field` rather than `p->field`. snake_case functions, PascalCase types, UPPER constants. Say "packet", not "datagram". Don't add comments to the owner's code, and keep theirs.
- **Git:** leave changes unstaged unless a commit or PR is asked for. Branch before committing on `main`.
