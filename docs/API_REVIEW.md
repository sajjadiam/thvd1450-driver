# API and complexity review

**Baseline:** 86a9180. **Scope:** portable library, not the application peripheral implementation.

## Decisions

| Area | Decision | Rationale |
| --- | --- | --- |
| Core vs transport | Retain separation | Core-only use needs no UART operations or UART state |
| Core GPIO/time table | Retain six declared slots | Wiring-specific writes preserve physical semantics; safe initialization and emergency release have different guarantees |
| UART table | Make has_events optional; read_rx already optional | Periodic service needs no duplicate event probe or library-owned RX ring |
| Timebase binding | NULL clock_port derives the core descriptor | Remove redundant application configuration; preserve explicit mismatch rejection |
| Public API | Keep current 20 symbols | Core-only and optional transport each have distinct lifecycle, diagnostics, event and scheduling operations; removing them would break current callers |
| Scheduler hints | Keep optional use | Bare-metal loop calls process periodically; no scheduler object is required |
| Completion and recovery | Retain wire-done, quiescence, bus-release and readiness evidence independently | Neither TC nor DMA feed completion establishes all four conditions |
| Memory | Keep caller-owned handles and immutable descriptors | No heap, hidden globals, forced buffer copy, packed structs or opaque byte-buffer alignment assumptions |

The optional transport has six mandatory UART callbacks: prepare_tx, start_tx,
take_events, request_abort, query_quiescent, configure_rx. Neither has_events
nor read_rx is mandatory. A tied core needs four callbacks; independent needs
five; DE-only needs four. This reduces the minimum tied+transport integration
from eleven to ten callbacks, not the number of declared slots (14).

## Memory and performance

The external STM32G0B1 bench records a 124-byte transport handle; see [target evidence](HIL_STM32G0B1.md). No stable target ABI is claimed. Actual sizeof depends on pointer,
size_t, enum representation and alignment. The handle includes snapshots,
retained terminal records, time guards and a borrowed TX descriptor; it
does not contain payload buffers. Place immutable descriptors in read-only
memory where the target/linker permits. Core-only builds can omit
thvd1450_transport.c entirely. Measure sizeof, map-file sections, stack
high-water mark and worst-case service time with the application compiler
before introducing packed structs, bitfields or reduced-width counters.
Avoid optimization by line count alone.

## Remaining tradeoffs

The transport is more complex than manual DE control because it owns a
transaction with asynchronous cancellation and failure reporting. A user
with an existing UART/protocol stack can choose the core alone. The six
mandatory UART operations are semantic contracts, not implementations of
hardware drivers. No mandatory MCU adapter, RX ring, scheduler, RTOS,
automatic arbitration or protocol is added.

The has_pending fallback intentionally returns true for initialized
non-fault states when the event hint is absent; call process periodically,
not in an unbounded drain loop. This is a conservative scheduling hint,
not a new hardware state or a promise of immediate progress.

## Verification

Existing host CI covers the prior baseline. The added minimal-binding test
covers no clock duplication, no event hint, no RX reader, normal TX,
RX notifications and abort. Run both regression suites and independent
header compilation on the new commit before claiming verification.
Baseline minimal-binding CI passed (run 47161228971). A transport instance-isolation regression is added in candidate preparation; verify its new CI. Hardware timing, actual ISR/DMA concurrency and target resource measurement remain open. No production qualification is implied.
