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
