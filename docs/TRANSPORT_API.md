# Asynchronous Transport API — Contract Review

**Status:** Hardened portable implementation and host regression tests published; representative external STM32G0B1 Auto DE interrupt HIL recorded; full hardware qualification pending.
**Baseline:** [Architecture](architecture.md), [Requirements](requirements.md), [Coding guidelines](CODING_GUIDELINES.md).
**Headers:** [transport](../src/thvd1450_transport.h), [UART port](../src/thvd1450_port.h).

The portable transport is optional. Its public API has ten operations, numbered in header order;
its source will follow the DRV8701 coding style with process physically last. The UART backend
can be IT, DMA or non-blocking polling; IT, DMA and polling are application implementation choices; no hardware backend is bundled.
No UART type, HAL handle, DMA register, scheduler, or MCU-specific identifier enters the portable API.

## 1. Ownership and admission

The application initializes the transceiver core, waits for RX-ready, consumes its terminal event,
then binds a fresh transport instance to that core and a preconfigured UART backend. The exact core
GPIO/time descriptor is derived from the core when clock_port is NULL; otherwise validate its identity. Validate supported TX mode
without changing GPIO; use thvd1450_get_binding_info to avoid accessing private core storage.
The transport exclusively owns core operations and the UART after successful binding. The v1 binding
is static for the device lifetime; no implicit rebinding or deinit is offered.

Only one accepted TX is outstanding. Reject a second send, a new send with an unread terminal result,
invalid lengths, zero/oversized timeouts, and unsupported wiring modes without accessing payload.
The TX descriptor is copied; bytes are not copied. The owner keeps the byte buffer immutable and
valid until a consumed terminal event explicitly confirms buffer_released for its generation.
A new generation is assigned for each accepted TX, wraps modulo 2^32 and skips zero. No new
generation may be armed until the previous hardware sources are retired; a token alone cannot fix
a stale interrupt.

TX mode is explicit: TIED supports TX, INDEPENDENT supports TX or TX_ECHO, DE_ONLY supports
TX_ECHO. Even in TX_ECHO, the transport suppresses local bytes rather than presenting them as
remote RX. Applications wanting raw echo may use the transceiver core and their own UART logic.

## 2. State/transition contract

| State | Required operation / success condition |
| --- | --- |
| INITIALIZING | Establish backend remote RX policy while core is RX-ready; publish RX_READY |
| RX_IDLE | Admit one TX if no terminal event is pending |
| TX_PREPARE | Suppress new RX; prepare generation; confirm TX pin idle high |
| TX_ENABLE_WAIT | Request configured TX mode; process/consume core result; await mode ready |
| TX_ACTIVE | Start UART exactly once on acceptance; await matching final WIRE_DONE and quiescence |
| TX_HOLD_WAIT | Wait physical minimum hold from observation of final WIRE_DONE |
| RX_RECOVERY | Request RX; await core readiness; open remote RX acceptance; commit TX_RESULT |
| ABORTING | Immediately initiate core release and UART abort, then recover RX and verify quiescence |
| FAULT | No TX; preserve outstanding buffer evidence; explicit recovery required |
| RECOVERING | Retry bounded cleanup, then restore RX or return FAULT; publish recovery result |

Start the hold timer when WIRE_DONE is first observed, not when DMA feed completes.
If quiescence is not yet true, retain the buffer; hold may run in parallel, but normal RX
recovery is not entered until both the hold and quiescence conditions are satisfied.
A wire-complete event followed by a cleanup failure is not TX success. TX success means local
physical transmission and normal turnaround, not a remote acknowledgment.

Every process call performs a fixed bounded amount of work; no polling loops inside API calls.
PENDING operations are retried idempotently on later service. BUSY has no side effects; ERROR may
leave hardware active. In particular start_tx may return ERROR after partial hardware arming, so
cleanup must run even though start did not report success. start_tx never returns PENDING.

## 3. Implemented core extension for transport

The core exports API 09 thvd1450_abort_to_rx and API 10 thvd1450_get_binding_info.
Existing API numbers 01–08 are preserved; process (08) remains physically last.

- Consume a committed core event before cancellation; no normal process step may run between
  the drain and abort request. An unread event causes BUSY without a write.
- Abort supersedes an uncommitted mode request and calls force_release immediately in the owner
  context. It then waits for the disable guard, restores RX through init_safe, and waits for
  the maximum RX/disable guard. No normal TX step survives cancellation.
- Repeated aborts during either cancellation guard return OK without new GPIO writes or
  restarting timers. The replacement request publishes MODE_READY for RX or FAULT; the
  superseded request has no separate terminal event.
- Failed immediate release latches FAULT and publishes unknown release evidence. A failed
  RX restoration uses the core fault-release path. A settled FAULT requires explicit recover;
  service the fault-release guard and consume its event first.
- thvd1450_get_binding_info returns the retained clock/GPIO descriptor, control profile and
  event-slot occupancy without hardware access. Transport never accesses private core fields.
- Abort never cancels UART/DMA itself; the transport must stop UART sources and independently
  establish TX-buffer quiescence. It must not wait for UART quiescence before initiating release.

Host tests exercise the core cancellation path (63 checkpoints); complete AT-003 still
requires transport integration tests. See [core tests](../tests/README.md).

## 4. Timeout, abort and competing events

Timeouts are explicitly **nominal counter ticks** (1 us nominal), not hard physical deadlines.
They begin at acceptance and expire on unsigned elapsed >= threshold. Both transaction and
cleanup durations must be in 1..INT32_MAX ticks. Service must occur before a complete wrap
from the relevant start; counter reset/freeze is outside the contract. Cleanup budget starts
when abort/failure processing begins. Initialization and explicit recovery use the cleanup budget.

Hold is a physical minimum in us: ceil(hold_us * tick_max_hz / 1000000) + 1, checked in uint64_t;
reject overflow and guards beyond INT32_MAX. Clock is exactly the core's timebase.
next_deadline selects the nearest due deadline using elapsed/remaining intervals, not numeric
minimum of wrapped absolute timestamps. Return now when any tracked deadline is due.

Precedence before an uncommitted success: accepted explicit abort, matching fatal port error,
transaction timeout, normal progress. If completion is first observed at the deadline, timeout
wins over success. Once a terminal result is committed it is immutable. No attempt is made to
infer an earlier physical event time from a late IRQ observation.

Abort is a request; the next owner process call prioritizes bus release and UART stop before
normal work. No maximum release latency is claimed without an owner-service/IRQ bound.
UART abort and core release/restore proceed independently. A failed UART abort does not justify
holding DE high. Cleanup failure is independent of the primary TX result (e.g. TIMEOUT with
cleanup_failed=true). If cleanup expires, enter FAULT even if the buffer is still owned.
Recovery repeats evidence for the original generation; no implicit TX retry is allowed.

## 5. UART backend and event contract

The port must retire prior hardware sources before preparing a generation, clear stale TC before
starting, and publish final WIRE_DONE only after the final stop bit. Feed completion is diagnostic
and cannot release DE. A TC detected during an underrun/idle gap is not final completion.
For STM32G0, IT feeds TXE/TXFNF and arms final TC handling after the last byte; normal DMA uses
DMA TC as feed completion and then checks final USART TC, including a TC already asserted at
handoff. Never clear a valid final TC merely because DMA completed. See architecture §10,
RM0444 USART chapter; exact register sequence and silicon errata review belong to the application.

take_events atomically consumes a generation-tagged TX flag snapshot plus independent RX flags.
Ignore mismatched TX generations without using them to release data. RX flags are independent of
TX IDs. A matching TX_ERROR wins over simultaneous WIRE_DONE. If event snapshot fails, treat it
as a port error rather than interpreting partial fields. query_quiescent is positive evidence
that no current or future access to that generation's bytes remains. It is not a substitute for
wire completion or bus release.

ISR-to-owner synchronization is backend-owned. On STM32G0 use bounded saved/restored PRIMASK
critical sections (including competing producers), explicit ordering, sticky errors and generation
retirement. No application callback or portable transport mutation from ISR. External wake hints
are optional; periodic service remains the fallback for missed notifications and polling backends.

## 6. RX delivery and buffer ownership

RX ring is optional and caller-backed in the application UART backend, not allocated in transport.
The port advertises max_rx_read to bound each read. A missing read_rx callback with zero
max_rx_read means unsupported. TX and RX buffer storage cannot overlap. Preserve previously
accepted remote bytes when switching to TX. IT RX uses drop-new on full ring with sticky overflow.
Circular DMA may overwrite unread data: account for HT/TC/wrap, detect loss, invalidate/resync
rather than presenting overwritten samples as valid. IDLE is not packet framing.

Suppress RX before DE assertion; discard local/transition bytes, handle high-impedance R with
board bias or gating, and open the remote acceptance window only after core RX readiness.
Opening is a backend-defined linearization point. Do not flush bytes accepted after that point.
The peer must not begin its response before the window is open; physical receiver readiness alone
is insufficient. This conservative policy can discard early peer data before declared readiness,
so the supported turnaround must be measured and documented. Optimization of early RX arming
is deferred, not implied by the API.

Terminal events are retained until consumed; RX flags are a separate coalesced mailbox. TX_RESULT
is published exactly once per accepted TX. A later RECOVERY_RESULT is a distinct operation and
can release a previously retained buffer; the original TX outcome remains unchanged.
A snapshot is diagnostic; only a consumed event with matching operation_id and buffer_released
permits application reuse. RX_ACTIVITY has no TX ownership meaning.

## 7. Verification gate before release

| ID | Scenario | Acceptance |
| --- | --- | --- |
| AT-001 | IT and DMA final completion | Early FEED_DONE never triggers hold/release; matching WIRE_DONE plus quiescence required |
| AT-002 | Stale TC/generation | No false completion; retire prior sources before reuse |
| AT-003 | Core abort at every transition | Immediate owner-context force_release; no later DE assertion from superseded request |
| AT-004 | Timeout at each transport phase | Primary timeout result retained; cleanup bounded; no false success |
| AT-005 | Abort/error/TC races | Defined precedence; exactly one TX terminal result |
| AT-006 | Partial start and failed cleanup | No premature buffer release; explicit recovery can confirm later release |
| AT-007 | Wrap and clock tolerance | Correct guard thresholds and earliest deadline across wrap |
| AT-008 | RX gating and optional ring | No local echo delivered; overflow observable; accepted remote bytes preserved |
| AT-009 | Two instances and invalid requests | No cross-instance mutation; rejected request has no side effects |
| AT-010 | Host compilation and target HIL | Strict C11 headers/implementation; measured turnaround, first/last bits and IRQ latency |

Core-level abort tests and initial transport regression tests exist; see [host verification](../tests/README.md). The full transport and hardware test plan is not yet complete. The exact STM32 backend choice (HAL, LL or CMSIS/direct
registers), pin allocation, baud range, timer clock tolerance and RX DMA ring capacity are still
open. No production or hardware readiness claim is made.

## Implementation status

The hardened source implements all ten public transport APIs. The initial local regression run passed under GCC and Clang with strict C11 flags and ASan/UBSan, using equivalent header declarations. Exact-checkout CI is a separate gate.

The transport samples hardware events again before committing success, including after RX opening. Cleanup requires successful UART retirement, independently confirmed quiescence, a safe core RX state, RX suppression/restoration and a healthy mailbox observation. The primary transaction outcome is preserved separately from cleanup failure. Core recovery is attempted at most once per cleanup episode. FAULT requires explicit recovery; no implicit retry or new TX is allowed. Unread terminal records defer owner progress until consumption; the backend must retain sticky notifications in the interim. RX reads are permitted in RX_IDLE and normal TX states, not in FAULT or cleanup. Periodic owner service remains required.

See [tests/README.md](../tests/README.md) for exercised cases and remaining gaps. See [STM32G0B1 HIL](HIL_STM32G0B1.md) for the limited external target validation.

## Minimal binding

The optional has_events hint may be NULL. The transport then conservatively reports pending in initialized non-fault states and relies on periodic service. read_rx remains optional. A NULL binding.clock_port resolves to the retained core clock; an explicit mismatch is rejected. No timing, error precedence or buffer-ownership rules are relaxed.

## Automatic direction extension

The existing contract describes software-owned direction. The approved hardware-auto design adds an explicit transport-only binding with application-owned peripheral DE, independent inactive-direction evidence and no core GPIO operations. See [HARDWARE_AUTO_DE.md](HARDWARE_AUTO_DE.md); the initial implementation and mock tests are present; complete regression and HIL verification remain separate gates.
