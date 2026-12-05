# Hardware automatic direction control

**Status:** Portable implementation, host regression and representative STM32G0B1 tied Auto DE interrupt HIL recorded; full HA-010 qualification remains open. See [target evidence](HIL_STM32G0B1.md).
**Baseline:** a23b2d3 (host-verified software direction).
**Scope:** Tied DE/nRE only for the first hardware-auto increment.
**Development:** Continue directly on main; no feature branch. Existing software behavior remains the default.

## 1. Ownership

Wiring and direction ownership are distinct. The hardware-auto profile connects
the active-high peripheral DE output to the tied DE/nRE node. The peripheral
owns the pin in normal operation. The application configures its alternate
function, polarity, timing, UART/DMA, IRQs, and emergency stop/rearm mechanism.
The library owns transaction admission, timeout, RX policy and terminal
evidence. It does not initialize USART or write direction registers.

| Capability | Software direction (existing) | Hardware auto (initial implementation) |
| --- | --- | --- |
| Tied | Yes | Yes |
| Independent | Yes | Not in first increment |
| DE-only | Yes | Not in first increment |
| Core-only manual modes | Yes | Not applicable |
| Optional transport | Yes | Yes |
| GPIO DIR writes | Core | None in normal operation |
| TX pre/post guard | Core/transport | Peripheral, verified by application contract |
| RX/disable guards | Core | Portable transport after confirmed inactive direction |

Do not instantiate a dummy GPIO core or supply callbacks that return OK
without establishing pin state. Do not mix software GPIO direction writes
and active peripheral DE. Any emergency pin mux takeover is exclusively
application-owned and must be glitch-free; the library never performs it.

## 2. Additive interface

Keep the existing software API and structs usable with their current
initializers. Prefer an explicit alternative hardware-auto transport
initialization path rather than silently switching modes based on missing
GPIO callbacks. No second Port header, no vendor-specific source.

Direction ownership declaration in thvd1450_port.h:

```c
typedef enum {
    THVD1450_DIRECTION_SOFTWARE = 0,
    THVD1450_DIRECTION_HARDWARE_AUTO
} thvd1450_direction_t;
```

The hardware-auto binding uses the existing UART port and a shared nominal
1 MHz clock descriptor, with no bound GPIO core. An application-provided
hardware-auto extension in thvd1450_port.h supplies:

- A validated physical timing capability: guaranteed minimum assertion
  and deassertion delays (integer ns, rounded down as guarantees).
- A non-blocking query of inactive direction and TX-source inhibition
  for the given generation, including generation zero at initialization.

Direction idle callback in thvd1450_auto_de_port_t:

```c
thvd1450_uart_status_t (*query_direction_idle)(
    void *context,
    uint32_t operation_id,
    bool *idle
);
```

OK + true is positive evidence that DIR is low and cannot be reasserted
by an old transfer, pending IRQ, DMA request or queued peripheral data.
Evidence must remain valid until a new explicit start. OK + false is not
ready; ERROR invalidates evidence. The port may use a documented hardware
state, conservative timing with retired sources, or actual pin observation.
A single GPIO low sample without retiring potential TX producers is not enough.
The existing query_quiescent remains independent; it proves buffer safety,
not direction state. Do not equate HAL_READY, DMA TC, UART TC or abort
callback with automatic direction idle unless the exact backend contract
and timing demonstrate that implication.

Extend existing request_abort semantics for hardware auto: initiate stopping
TX producers and establishing an inactive direction immediately on owner
service; retries are idempotent and bounded. No new TX is allowed until
explicit start of a fresh prepared generation. If the application cannot
provide safe bounded abort/release, this profile is unsupported.
A port failure must never be reported as a successful release.

The existing software core API remains unchanged; no fake MODE_READY,
GPIO pin state or software core snapshot is manufactured for hardware auto.
The transport's bus_release_confirmed evidence comes from the hardware-auto
query plus disable guard, not a stale software snapshot.

## 3. Timing and admission

The application supplies the worst-case guaranteed hardware assertion and
hold delays; the transport checks them against the configured physical
minimum guards before admission. Reject missing or inadequate capabilities
rather than silently clamp a delay or switch to software control. Runtime
baud, oversampling, peripheral clocks and DE configuration are immutable
during a binding; changes require a defined reinitialization procedure.

Default minimum policy remains 10 us TX enable, 1 us TX hold, 14 us RX enable,
1 us disable. TI's enable test conditions hold the other control input fixed,
so these are provisional tied-profile policy values, not independently
guaranteed simultaneous-switch limits. Validate the actual board.

For STM32G0 USART (not LPUART), RM0444 Rev 6 section 33.5.20 defines 5-bit
DEAT/DEDT in sampling periods. With an upper bound Bmax on actual baud and
oversampling O = 8 or 16:

    n = ceil(required_delay_seconds * Bmax * O)
    require 0 <= n <= 31

Use checked integer/rational arithmetic and never round the required delay
down. Use a conservative lower-bound physical duration when reporting
configured capability to the library. Account for all clock tolerances and
any additional hardware uncertainty. The peripheral field encoding is
application-specific and must not enter the portable API.

Examples at nominal baud only (no tolerance margin):

| Baud | Oversampling | DEAT for 10 us | DEDT for 1 us | Feasible |
| ---: | ---: | ---: | ---: | --- |
| 115200 | 16 | 19 | 2 | Yes |
| 250000 | 16 | 40 | 4 | No |
| 250000 | 8 | 20 | 2 | Yes |
| 1000000 | 16 | 160 | 16 | No |
| 1000000 | 8 | 80 | 8 | No |

Do not reuse this USART formula for LPUART; its timing encoding is different.
Hardware direction reduces normal DE jitter, not all transaction latency.
RX enable guard starts only after positive inactive-direction evidence.
For conservative first implementation use the existing wrap-safe elapsed
time conversion including one phase tick and clock upper bound. The disable
and RX guards may run in parallel; do not mark bus release before the
disable guard or open RX before the RX guard. Actual receiver readiness
and backend acceptance are separate; HIL must characterize the earliest
permitted peer response.

## 4. Normal transport sequence

1. Initialize: require a safe inactive direction (generation zero) and
   no live TX sources. Apply RX/disable guards before opening remote RX.
2. Accept send: retain caller buffer, allocate generation, invalidate RX
   readiness; suppress RX and prepare UART. Clear obsolete release evidence
   before any operation that could assert DE.
3. Start UART without requesting core TX or waiting for a software TX guard.
   The peripheral enforces assertion timing before the first start bit.
4. Require matching final WIRE_DONE. FEED_DONE is diagnostic only.
   The peripheral enforces configured hold; do not add a software delay
   expecting to keep DE high after the peripheral already released it.
5. Obtain stable inactive-direction evidence, independently query buffer
   quiescence. Start RX/disable guards from the owner observation of stable
   idle, never from TC alone. Both conditions may progress independently.
6. After guard expiry open remote RX, then recheck events/deadline before
   committing TX_RESULT. No success without wire completion, release,
   quiescence and RX acceptance.

A delayed quiescence check must not hold hardware DE high. Stable idle may physically precede TC; the initial implementation deliberately observes idle after matching TC, so it never treats a pre-start idle sample as completion. Handle start BUSY without side effects; ERROR may
leave active hardware. One accepted TX, one retained terminal event.

## 5. Abort and recovery

Before further normal TX steps, request abort for the current generation.
No software core cancellation is called in hardware-auto mode. Stop TX
and establish inactive direction; query quiescence and stable direction
independently. Apply RX/disable guards only after stable direction is
established, then restore RX acceptance when all cleanup conditions hold.
Retain existing abort > fatal error > timeout > normal progress priority.
Timeout budgets are nominal counter ticks; cleanup has its own budget.

If direction remains unknown or cannot be made inactive, report
cleanup_failed=true, bus_release_confirmed=false, rx_ready=false and enter
FAULT. Report buffer_released only on positive quiescence, even if direction
is unknown. If direction is released but DMA remains active, retain buffer
ownership. Explicit recovery repeats bounded cleanup and never retries TX.
Emergency release can truncate a frame. No maximum physical release
latency is claimed without a target-specific bound.

## 6. Implementation and regression gates

| ID | Scenario |
| --- | --- |
| HA-001 | Explicit hardware-auto init, tied only, no GPIO core/callback invocation |
| HA-002 | Reject insufficient timing, missing idle query, wrong wiring/owner, invalid clock |
| HA-003 | Start occurs without software DE pre-enable; software regression unchanged |
| HA-004 | Matching final TC, delayed DE release, stale/early idle and DMA feed events |
| HA-005 | RX and disable guard boundaries, wrap, frequency tolerance, independent quiescence |
| HA-006 | Abort and timeout before start, after start, after TC, during RX recovery |
| HA-007 | Failed direction release vs failed quiescence, retained buffer, explicit recovery |
| HA-008 | Port BUSY/PENDING/ERROR, partial start, generation isolation and deadline precedence |
| HA-009 | Two instances, software and hardware auto simultaneously |
| HA-010 | Actual STM32 pin mux/DEAT/DEDT, first/last bits, IRQ/DMA gaps, emergency release and RX turnaround |

Host mock tests validate software contracts only. Actual automatic DE behavior,
idle detection and abort recovery require board verification. In particular,
measure any gaps between bytes due to interrupt latency, DMA starvation or
FIFO behavior; automatic DE can toggle between separately fed frames.
Continuous-frame requirements belong to the UART/protocol integration.

## References

- ST RM0444 Rev 6, section 33.5.20, p. 1030; USART_CR1 DEAT/DEDT and
  USART_CR3 DEM/DEP. [Reference manual](https://www.st.com/resource/en/reference_manual/rm0444-stm32g0x1-advanced-armbased-32bit-mcus-stmicroelectronics.pdf).
- TI SLLSEY3E, sections 7.8 and 9.4.1.
  [THVD1450 datasheet](https://www.ti.com/lit/ds/symlink/thvd1450.pdf).
- Existing [transport contract](TRANSPORT_API.md) and [porting guide](PORTING_GUIDE.md).

## 7. Published entry point

`thvd1450_transport_init_auto_de(handle, config, port)` uses `thvd1450_auto_de_config_t` and `thvd1450_auto_de_port_t`. The latter retains the existing UART descriptor and a `thvd1450_port_t` clock descriptor with only get_time_us and tick_max_hz required; no GPIO core is initialized or bound. Existing public software config, binding and UART structs are unchanged. The caller-owned transport handle grows; rebuild from source (no stable ABI). Hardware-auto init expects application RX delivery initially suppressed, a safe configured peripheral and no outstanding TX. A failed initialization attempts UART abort/release, reports FAULT and permits explicit recovery. The existing TX_HOLD_WAIT state is reused to wait for peripheral idle, guard expiry and quiescence, not a software DE hold. Periodic service is required. The initial mock tests cover validation, normal delayed release, wrap-safe initial guards, independent cleanup failures, cancellation and timeout. Full HA-001–HA-009 coverage and HA-010 hardware validation remain open.

## 8. Extended regression and review

The initial exact-checkout CI passed (run 47337781659). The extended suite adds cancellation and timeout at all four reachable automatic normal states, partial start, pending/busy retries, TC at the deadline, lost idle evidence, low DIR with unretired sources, 1.1 MHz upper clock bound across rollover and mixed software/hardware instances. Completed automatic RX guards are removed from next_deadline after service; the transaction/cleanup budget remains active. A lost idle observation invalidates both guards and the abort acknowledgement during cleanup; bounded release is retried and an unconfirmed final release receives one last best-effort abort without claiming success. No API additions. The mock models source retirement separately from pin level; real IRQ/DMA retirement and HIL remain application duties. This is representative coverage, not exhaustive state-space or fault-injection proof. New CI must be confirmed separately.

## 9. Target evidence (2026-12-05)

See [STM32G0B1 HIL](HIL_STM32G0B1.md) for the actual interrupt backend, stress/fault results, five baud profiles, oscilloscope readings and linked resources. HA-010 is partially evidenced; startup, differential bus release/R readiness, interbyte glitches, emergency-release bound, DMA and concurrent load remain open. No change to portable timing policy.
