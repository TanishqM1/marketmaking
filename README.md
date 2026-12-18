this is in progress ok!!!

here is a tldr with a bunch of buzz words.
c++23, python, linux

core 0: network ingestion & write into spsc

core 1: entire hot path (spsc reads from core 0, orderbook update, strategy + risk, order entry)

core 2: logging/telemetry (spsc from core 1, track ingestion, packet drop, network latency, etc)

core 3: performance stats (pnl, averages, decisions, rejectons, etc.)

core 4: final params (hyperparams for order entry, manual risk aversion, etc.)

- linux efficient memory (mlock, prefaulting, hugepages)
- kernel bypass (ITCH datafeed, multicast udp ingestion; arbitration; gap recovery, kernel bypass dma into spsc ring buffer of packet slots")
- local orderbook state (itch message types supported, logging/telemetry queue feed, tick-to-trade latency profiling)
- mock strategy/risk check (im not a qr/qt im sorry)
- outbound tcp order entry
- post trade hypothetical analysis, pnl, mocked market messaging, etc.



decided to make this to mainly learn low level optimization in cpp. trying to focus on compile time efficiency with template meta-programming, inlining functions, and declaring most probable branch routes.


## mm decisions

### Resources
- [learncpp.com](https://www.learncpp.com) — learn cpp!
- Trading Systems Developer Interview Guide — Learning HFT coding!
- https://web.stanford.edu/class/msande448/2021/Final_reports/gr1.pdf

### Project ideas
- hft hot path (mock strategy/risk) (cpp)
- options pricing engine (cpp)
- market data replay simulator (cpp/python)

### Core layout
(see the core 0–4 list at the top)

### network ingestion & write into spsc
* TODO
    * separate ingestion core
    * kernel bypass
    * func to write into ring buffer
    * func to read from ring buffer
    * ensure busypolling
    * how we guarantee atomicity in reads & writes

### some edge cases
* empty packet ? —> we should handle it appropriately (skip!)
* packet too big ? —> we should drop it!
* unknown stock locate -> we should skip it!
* partial packet -> drop it!
* make static test assertions for hugepage startup, prefaulting
* unknown message type -> drop it!
* based on stock locate, make sure it’s one that we need! —> if not, drop it!
