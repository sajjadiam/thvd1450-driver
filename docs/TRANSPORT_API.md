# Asynchronous Transport API — Contract Review

**Status:** Header contract published; implementation, host compilation and tests pending.
**Baseline:** [Architecture](architecture.md), [Requirements](requirements.md), [Coding guidelines](CODING_GUIDELINES.md).
**Headers:** [transport](../src/thvd1450_transport.h), [UART port](../src/thvd1450_transport_port.h).

The portable transport is optional. Its public API has ten operations, numbered in header order;
its source will follow the DRV8701 coding style with process physically last. The UART backend
can be IT, DMA or non-blocking polling; IT and DMA TX are v1 commitments, not implemented features.
No UART type, HAL handle, DMA register, scheduler, or MCU-specific identifier enters the portable API.

## 1. Ownership and admission

The application initializes the transceiver core, waits for RX-ready, consumes its terminal event,
then binds a fresh transport instance to that core and a preconfigured UART backend. The exact core
GPIO/time descriptor is supplied as clock_port. Validate descriptor identity and supported TX mode
without changing GPIO; a small core query API may be needed to avoid accessing private core storage.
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

## 3. Mandatory core extension before transport implementation

The existing core cannot cancel a TRANSITIONING mode request. Waiting for its normal transition
would allow a pending DE assertion to occur after cancellation. Do not implement abort by simply
requesting RX or manipulating the private core fields from transport.

Proposed additive API: thvd1450_abort_to_rx(handle), owner context only. Preserve existing
API 01–08 numbers; append new API before the final process implementation section while retaining
its original API 08 label. Final header/API number to be assigned during core extension.

Contract to implement and test:
- If a terminal event is unread, the owner first consumes it; transport owns and drains the one
  core slot before initiating cancellation. No normal process step may run between that drain and
  the abort request. This is bounded and does not wait for any timer.
- Cancel an outstanding normal mode sequence, invalidate readiness and prevent further DE
  assertion. Call the existing port force_release immediately in this owner call, even if an
  enable or disable guard is active. No UART wait precedes release.
- After successful force_release, wait the disable guard, then establish safe RX using init_safe
  and wait the maximum applicable RX/disable guards. In independent wiring, nRE may be unknown
  after force_release; init_safe must restore it without asserting DE.
- A successful abort publishes one new terminal cancellation-to-RX outcome, explicitly associated
  with the replacement RX request. The cancelled in-flight request is superseded, not reported
  as successful; this exception to normal terminal accounting must be documented. An already
  committed earlier terminal record must be consumed, not silently overwritten.
- If release or safe RX initialization fails, latch FAULT, retain conservative release evidence
  and report failure; explicit recovery is required. Transport may retry bounded recovery using
  the ordinary core recover contract only after fault event/guard servicing.
- In FAULT with a release guard already pending, service that guard without executing any normal
  mode step. If fault release failed, explicit safe recovery/release must be attempted during
  transport cleanup. No failed GPIO operation is interpreted as a known released bus.

The current core is not modified in this design increment. Both the new cancellation API and a
read-only core binding/capability query are implementation prerequisites, not available symbols.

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
RM0444 USART chapter; exact register sequence and silicon errata review belong to the adapter.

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

RX ring is optional and caller-backed in the UART adapter, not allocated in transport.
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

These tests are planned, not executed. The exact STM32 backend choice (HAL, LL or CMSIS/direct
registers), pin allocation, baud range, timer clock tolerance and RX DMA ring capacity are still
open. No production or hardware readiness claim is made.
