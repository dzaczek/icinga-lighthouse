# Icinga queries in a background task (non-blocking panel)

Date: 2026-12-05 · v5.5.0 → v5.5.1 · Owner chose approach A in conversation.

## Problem
- `checkIcinga()` runs inside `loop()`. While a query waits on DNS, TCP, TLS or a read timeout, nothing else runs: the web panel, console, LED and relays.
- An unreachable HTTPS Icinga costs about 5 s per query, with two queries per cycle.
- The interval was measured from the start of a cycle, so a short interval left `loop()` blocked almost all the time.
- Soak test: the panel was dead for two days and the device only answered ping.

## Approaches
- **A (chosen):** queries run in their own FreeRTOS task on core 0. `loop()` hands it a copy of the config and later applies the result.
- B: shorter blocking only. The panel still freezes for about 5 s per cycle. Rejected as the main fix, but two parts are kept (below).

## Design
- **`PollCtx`:**
  - Input: a snapshot of URLs, mode, auth and `eth_active`.
  - Output: per-query alarm flags, error flags, status text, object name, next check, the last `Date` header, the custom error, and up to 4 error records.
- **Worker side:** the query code writes only into the `PollCtx`, never into globals.
- **Main side:** `applyPoll()` runs on the main loop and does everything with globals:
  - error log, clock from the `Date` header, status, confirmation count, reachability, `logLine`.
- **Handshake:** `poll_state` is an atomic flag with three values: idle, busy (the worker owns the job) and done (the main loop applies the result and sets idle).
  - The next cycle's interval is counted from the end of the previous cycle.
- **Skip after transport failure:** a transport failure (connect, TLS or DNS) marks that `host:port` dead for the rest of the cycle. Later queries to the same server are skipped, and one error is logged instead of two or three.
- **W5500 sharing:** while a poll is busy, the main loop does not touch the W5500 (`Ethernet.maintain`, link check, NTP over Ethernet). The Ethernet IP is cached for the panel.
- **Watchdog:** the worker task is on the task watchdog (90 s). It resets the watchdog between queries and while idle.
- **Sync wrapper:** `checkIcinga()` stays as snapshot, run, apply (tests).
- **Simulator:** the sim runs the worker in a `std::thread`.

## Left to the builder
Task stack size and priority, and the test server used for the hang test.
