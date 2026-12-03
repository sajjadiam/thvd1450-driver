# THVD1450 Driver — Software Architecture

**Status:** Approved architectural choices; detailed API contracts proposed, portable core and host tests implemented; portable transport and initial host tests implemented; STM32 adapters and hardware validation pending.  
**Language:** ISO C11 (freestanding embedded C)  
**Execution:** Non-blocking, bare-metal, event-driven hybrid  
**First target:** STM32G0B1CBT6  
**Selected license:** MIT (license text and copyright notice to be added separately)  
**Requirements:** [Driver Requirements](requirements.md)

This document resolves the architectural choices left open in the requirements baseline. It is not a claim that the library, adapters or tests already exist.

## 1. Architecture decisions

| ID | Decision | Rationale |
| --- | --- | --- |
| ADR-001 | C11, portable core, no heap | Predictable resource ownership; vendor-independent host tests |
| ADR-002 | Function pointers and per-instance context | Multiple devices and replaceable hardware implementations |
| ADR-003 | Main-loop state machine with interrupt-produced events | Single state owner; bounded, non-blocking operations |
| ADR-004 | UART interrupt and DMA backends in v1 | Both transfer mechanisms available without changing core; polling remains an extension |
| ADR-005 | 32-bit free-running microsecond timebase | Simple modular elapsed-time arithmetic |
| ADR-006 | Caller-owned TX buffers; optional caller-backed RX ring | Avoid mandatory copies and fixed core RAM allocation |
| ADR-007 | Immediate status plus asynchronous events | Separate request acceptance from operation completion |
| ADR-008 | Tied and independent DE/nRE wiring | Current board uses one DIR GPIO; general architecture supports independent control |
| ADR-009 | STM32G0B1CBT6 first hardware adapter | Actual target for initial hardware validation |
| ADR-010 | MIT | Permissive licensing selected by project owner |

DE-only control (nRE tied low) is retained as a third compatible wiring profile from the requirements, with implementation/testing proposed for v1. No MCU pin assignment, USART instance, clock tree or baud rate is assumed.

## 2. Layer boundaries

```mermaid
flowchart TD
    A["Application / protocol"] --> T["Optional asynchronous transport"]
    A --> C["Transceiver core: modes and timing"]
    T --> C
    T --> U["UART port contract"]
    C --> P["GPIO / time port contract"]
    U --> S["STM32G0 UART IT or DMA adapter"]
    P --> H["STM32G0 GPIO / TIM2 adapter"]
    S --> D["D / R"]
    H --> E["DE / nRE"]
    D --> X["THVD1450"]
    E --> X
    X --> B["RS-485 bus"]
    I["USART / DMA ISR"] --> S
```

- **Transceiver core:** only mode control, wiring capabilities, timing and readiness. No UART, DMA, HAL, CMSIS or RTOS dependency.
- **Transport:** owns a single asynchronous TX transaction, sequences the core and UART port, manages timeout/abort and publishes completion. Optional for users who already have a UART stack.
- **Port:** supplies bounded operations, hardware event snapshots and timing. Owns target-specific register access and ISR synchronization.
- **Application:** owns bus arbitration, framing, addressing, CRC, retry policy and protocol timing.

A transport instance exclusively owns its transceiver and UART while bound. Direct application mode requests must not bypass that ownership. Separate instances must not drive the same GPIO/UART resources concurrently.

## 3. Proposed source layout

```text
src/
    thvd1450.h
    thvd1450_port.h
    thvd1450_config.h
    thvd1450.c
    thvd1450_transport.h
    thvd1450_transport_port.h
    thvd1450_transport.c
ports/
    stm32g0/
        thvd1450_stm32g0.h
        thvd1450_stm32g0.c
        thvd1450_stm32g0_uart_it.c
        thvd1450_stm32g0_uart_dma.c
examples/
    stm32g0b1cbt6/
tests/
    unit/
    mocks/
docs/
    requirements.md
    architecture.md
```

Core headers and thvd1450.c are in flat src/ following [CODING_GUIDELINES.md](CODING_GUIDELINES.md), adapted from DRV8701_lib. Core host tests are in tests/. Transport headers, source and initial host tests are published; platform adapters remain planned. See [Transport API contract](TRANSPORT_API.md).

## 4. Hardware control and transition planning

nRE denotes the physical active-low receiver-enable pin, not a logical receiver-enabled Boolean.

| Mode | DE | nRE | Tied | Independent | DE-only |
| --- | --- | --- | --- | --- | --- |
| RX | 0 | 0 | Yes | Yes | Yes |
| TX | 1 | 1 | Yes | Yes | No |
| TX_ECHO | 1 | 0 | No | Yes | Yes |
| STANDBY | 0 | 1 | No | Yes | No |

Validate the requested mode before changing GPIO. In tied mode, a single DIR write sets both pins; never use separate DE and nRE writes on the same GPIO. In independent mode, preserve the current receiver state when possible and do not enter an unintended shutdown interval. A transition that enables a path must establish readiness before using that path. TX_ECHO is not full duplex or guaranteed collision detection.

Initial transition policy (conservative, subject to HIL verification):

| Transition | Tied | Independent / DE-only as applicable |
| --- | --- | --- |
| Initialization to RX | DIR low; RX guard | DE low first; nRE low where controllable; RX guard |
| RX to TX | DIR high; TX guard | Assert DE with nRE low; wait TX guard; then disable receiver and wait its disable guard if requested |
| TX to RX | DIR low; RX and bus-release guards in parallel | Enable receiver with DE high; wait RX guard; then release DE and wait bus-release guard |
| RX to TX_ECHO | Unsupported | DE high with nRE low; TX guard |
| TX_ECHO to RX | Unsupported | DE low; bus-release guard; receiver already enabled |
| RX to STANDBY | Unsupported | Keep DE low, set nRE high; receiver-disable guard |
| STANDBY to RX | Unsupported | DE low, nRE low; RX guard |
| Other supported transitions | As allowed by mode table | Compose safe steps; no new TX until all required guards complete |

For TX to RX in independent wiring, the pre-release receiver-enable interval adds bus occupancy. The transport must already have completed UART transmission and its hold guard before this sequence; any local echo or transitional RX samples are isolated. A later optimized sequence may be used if verified against the actual conditions. Abort skips pre-release sequencing and attempts DE low immediately, then recovers RX. STANDBY must never be reached via an unintended transmit state.

## 5. Timing contract

TI SLLSEY3E §7.8, p. 11 supplies these limits under its stated test conditions:

| Operation | Maximum |
| --- | ---: |
| Driver enable, nRE low | 50 ns |
| Driver enable, nRE high | 10 us |
| Receiver enable, DE high | 110 ns |
| Receiver enable, DE low | 14 us |
| Driver disable | 25 ns |
| Receiver disable | 28 ns |
| Driver propagation | 20 ns |
| Receiver propagation | 40 ns |

For v1, use conservative configurable minimum elapsed guards of 10 us (TX enable), 14 us (RX enable), 1 us (driver/receiver disable), and 1 us (post-UART-TC hold). The latter two are software margins, not datasheet values. The enable delays for simultaneous tied-pin transitions are provisional and must be measured; the datasheet specifies the other control signal held at a particular level. Shorter independent-mode guards are an optimization deferred until measured.

### 5.1 Quantization and wrap

A counter with 1 us nominal resolution does not guarantee that a difference of N counts represents N complete microseconds after an arbitrary-phase GPIO edge. Take the timestamp after the port has established the requested pin output (including any necessary ordering/synchronization). For a required physical guard g, compute:

```text
threshold_ticks = ceil(g * f_tick_max) + 1
```

Here g is in seconds and f_tick_max is the maximum possible actual tick rate in Hz, including clock tolerance. At an ideal 1 MHz tick rate, the nominal thresholds for 10 us, 14 us and 1 us are 11, 15 and 2 counts, respectively. Use checked integer arithmetic when deriving thresholds from configured times and frequency; reject overflow. Do not silently use the nominal clock as a worst-case bound.

```c
static inline bool elapsed_at_least(uint32_t now,
                                    uint32_t start,
                                    uint32_t ticks)
{
    return (uint32_t)(now - start) >= ticks;
}
```

The nominal counter wraps every 4294.967296 seconds. Limit durations to INT32_MAX ticks; the application must service active timers sufficiently often to observe expiration before a full counter cycle elapses from start. A stopped/reset/reclocked counter invalidates outstanding deadlines. Debug freeze and low-power modes require an explicit policy; normal v1 operation assumes a running timebase.

### 5.2 Latency budget

The process function does not wait for time to elapse. Guards are minimum delays, not fixed execution times. Actual release latency includes IRQ delivery, event publication, main-loop scheduling, GPIO latency, hold/receiver sequencing and transceiver disable time. A bound on main-loop service interval and interrupt latency is required before claiming a maximum turnaround. Each multi-step transition may incur another service interval.

The application must verify that the earliest peer start bit arrives only after local RX is ready. Hardware-assisted DE or timer-compare scheduling may be introduced later if measured software latency is insufficient. Neither a 50 Mbps transceiver rating nor a 1 us timebase implies 50 Mbps system operation.

## 6. State machines

### 6.1 Transceiver core

States: UNINITIALIZED, TRANSITIONING, READY, FAULT. Current applied pin state, requested mode and ready mode are distinct. A mode is not reported ready until its transition steps and guards have finished. Invalid/unsupported requests cause no GPIO changes. Fault means commanded hardware state cannot be trusted; recovery requires explicit successful safe reinitialization via thvd1450_recover. Core terminal events are retained until consumed; no subsequent normal request may overwrite an unread event. In FAULT the core may service a release guard after a successful force_release; a fault event must not claim release before this guard. A failed release remains unknown.

### 6.2 Asynchronous transport

```mermaid
stateDiagram-v2
    [*] --> INITIALIZING
    INITIALIZING --> RX_IDLE: RX ready
    RX_IDLE --> TX_PREPARE: accepted TX
    TX_PREPARE --> TX_ENABLE_WAIT: UART idle / RX policy applied
    TX_ENABLE_WAIT --> TX_ACTIVE: transceiver ready / start UART
    TX_ACTIVE --> TX_HOLD_WAIT: final physical UART TC
    TX_HOLD_WAIT --> RX_RECOVERY: hold elapsed / request RX
    RX_RECOVERY --> RX_IDLE: bus released / RX ready / completion event
    TX_PREPARE --> ABORTING: error / abort / timeout
    TX_ENABLE_WAIT --> ABORTING: error / abort / timeout
    TX_ACTIVE --> ABORTING: error / abort / timeout
    TX_HOLD_WAIT --> ABORTING: error / abort / timeout
    RX_RECOVERY --> ABORTING: error / abort / timeout
    ABORTING --> RX_IDLE: recovered / failure event
    ABORTING --> FAULT: cleanup failed
    INITIALIZING --> FAULT: initialization failed
    FAULT --> INITIALIZING: explicit recovery
```

TX_ACTIVE encompasses both filling the UART and draining its shift register. The port, not the core, distinguishes DMA completion, FIFO empty and physical transmission complete. No frame may be marked successful until physical completion and normal turnaround succeed. A TX result describes local transmission only, not remote reception or protocol acknowledgment.

The main loop calls process periodically; each call performs a bounded number of steps and returns without waiting. There is one accepted transaction per transport instance, no implicit TX queue, and no user callbacks from interrupts. The transaction timeout begins at acceptance, covers preparation through normal recovery, and uses a separate bounded cleanup deadline after failure. Events received at or after the observed deadline are resolved conservatively as timeout unless completion had already been committed. Explicit abort and fatal port errors take precedence over an uncommitted success.

## 7. Port and public API contracts (proposed)

The published core headers in src/ are the current declaration contract. The following earlier sketch is superseded by thvd1450_port.h: separate port status, operation table, init_safe, force_release and maximum tick frequency. UART header declarations are now published in src/thvd1450_transport.h and src/thvd1450_transport_port.h; the detailed behavioral contract is in [TRANSPORT_API.md](TRANSPORT_API.md) and supersedes the earlier provisional transport sketch where necessary.

See [thvd1450_port.h](../src/thvd1450_port.h) for the actual port declarations.

The port requires only callbacks appropriate to its wiring profile, plus time. GPIO writes return after the output is established or conservatively bounded. A success is not a readback verification of the external transceiver. Context, configuration, instances, UART resources and buffers remain valid for the duration of their use.

The separable UART port provides:

| Operation | Contract |
| --- | --- |
| prepare_tx | Non-blocking preparation; TX pin idle high; clear/retire stale transfer state before start |
| start_tx | Start IT or normal-mode DMA using caller buffer and operation ID; return promptly |
| take_events | Atomically snapshot and consume pending hardware events, including operation ID and errors |
| request_abort | Stop accepting new TX data and initiate hardware quiescence without blocking |
| query_quiescent | Confirm no DMA/ISR can access the outstanding TX buffer |
| configure_rx | Apply receive gating/echo policy, with explicit handling of stale bytes and UART errors |

Preparation/abort/RX operations may return pending and be revisited by process. The port must define bounded step execution, transaction identity, error reporting and hardware quiescence. It must not publish TX_WIRE_DONE until the final byte has been submitted and its stop bit completed, not an earlier idle gap.

Proposed public operations:

| API | Semantics |
| --- | --- |
| thvd1450_init | Validate configuration and start RX initialization |
| thvd1450_request_mode | Accept an asynchronous supported mode change |
| thvd1450_process | Advance transceiver-only state machine |
| thvd1450_get_state | Return applied/requested/ready state snapshot |
| thvd1450_recover | Explicit fault recovery toward RX |
| thvd1450_take_event | Consume retained core terminal event |
| thvd1450_has_pending | Immediate work or unread event |
| thvd1450_next_deadline | External scheduling hint |
| thvd1450_abort_to_rx | Supersede pending mode and immediately initiate release |
| thvd1450_get_binding_info | Read-only binding metadata |
| thvd1450_transport_init | Bind a configured UART port and exclusive core |
| thvd1450_transport_send | Accept one buffer, length and timeout; no copy |
| thvd1450_transport_process | Advance transport and its bound core |
| thvd1450_transport_abort | Request cancellation |
| thvd1450_transport_take_event | Consume a pending application event |

All public calls are main-context only; no reentrancy. Init acceptance does not imply immediate RX readiness. Byte-oriented v1 supports UART payloads up to 8 bits per data unit; 9-bit payloads are deferred. Length is size_t and must be within the selected backend's documented maximum; zero length and invalid timeouts are rejected. DMA buffers must be accessible to DMA.

## 8. ISR-to-main synchronization

The main loop is the sole writer of the portable state machine and application events. UART/DMA ISRs service the hardware and publish small, per-instance records to a port-owned mailbox. Separate terminal flags may be latched together; errors are sticky until consumed. Do not overwrite an unread terminal event or silently lose overflow/error information.

On the first target, use short, bounded critical sections with saved/restored PRIMASK around mailbox updates/snapshots (including any competing ISR producers); use CMSIS intrinsics and appropriate compiler ordering in the port. Never hold interrupts disabled during a buffer copy, callback or hardware wait. The exact IRQ priorities and maximum masked duration belong in the adapter validation. C volatile alone is not a synchronization protocol. Do not assume C11 atomics are lock-free or ISR-safe on Cortex-M0+.

An operation ID and hardware retirement/flag clearing are both necessary to prevent an old interrupt from completing a new transfer. The port must quiesce prior hardware sources before assigning a new generation; tagging a stale interrupt with the current ID is not a valid solution.

## 9. Buffer and error ownership

- TX is caller-owned; the caller must keep data unchanged until a terminal event confirms the UART/DMA no longer accesses it.
- RX ring is optional and caller-backed; the RX backend owns production, the application owns consumption. Define occupancy, overflow and synchronization explicitly. For IT RX, drop-new with sticky overflow is the initial policy. For circular DMA RX, unread data may be overwritten by hardware; detect/report data loss and resynchronize rather than presenting it as valid. DMA wrap/HT/TC accounting and maximum service latency must prevent ambiguous laps; IDLE is a notification, not packet framing.
- RX disabled intervals and local echo are not remote payload. Gate or classify samples in the adapter; preserve legitimate bytes arriving after receiver readiness. Avoid flushing after the receive window has opened.
- Immediate statuses: OK (accepted or synchronous success), INVALID_ARG, INVALID_STATE, NOT_INITIALIZED, UNSUPPORTED, BUSY, PORT_ERROR, NO_DATA. Async results: RX_READY, MODE_READY (core), TX_COMPLETE, TX_ABORTED, TX_TIMEOUT, TX_ERROR, RX_OVERFLOW/RX_ERROR, FAULT as appropriate. These names are provisional.

A terminal TX record is retained until consumed; reject another TX while it is outstanding. RX notifications may be coalesced, not terminal TX outcomes. On error, attempt immediate bus release and UART abort, then recover RX if possible. If GPIO release cannot be established, report bus state unknown. If hardware cannot be quiesced by cleanup deadline, enter FAULT, report buffer still owned by backend and forbid reuse until explicit recovery confirms quiescence. A failure event alone must not release a buffer still read by DMA. No busy waits or silent failure-to-success conversions.

## 10. STM32G0B1CBT6 adapter

ST DS13560 Rev 6 identifies TIM2 as a 32-bit general-purpose timer, and RM0444 Rev 6 describes USART interrupt and DMA operation.

| Resource | v1 design |
| --- | --- |
| GPIO | Software DIR or independent DE/nRE; initialize inactive output latch before enabling output mode; external reset bias recommended |
| TIM2 | Free-running upcounter, ARR = UINT32_MAX; PSC = f_TIM2 / 1 MHz - 1 when the ratio is exact and fits 16 bits |
| USART | Conventional asynchronous UART, separate TX/RX pins; external transceiver supplies half duplex; no USART single-wire half-duplex mode |
| IT TX | TXE/TXFNF feeds data; arm TC interrupt only after final data submitted |
| DMA TX | Normal DMA, DMA completion means buffer submitted; disable DMA request/retire DMA, then monitor final USART TC; do not clear a valid final TC at handoff |
| IT RX | RXNE/RXFNE and error IRQs, optional ring |
| DMA RX | Optional circular DMA ring, HT/TC plus optional IDLE notifications; account for wrap and errors |
| NVIC | Route shared IRQs to correct peripheral/instance; verify priorities and latency |

TIM2 clock must be derived from the actual RCC/APB configuration, not assumed equal to CPU clock. For a confirmed 64 MHz timer kernel clock, PSC = 63. Load prescaler/ARR correctly before starting the timer. Verify clock tolerance and debug/low-power behavior. No prescaler or baud rate is hardcoded in the portable core.

RM0444 Rev 6, USART transmission and DMA sections (pp. 995–996, 1026–1027) establish that the final USART TC, not DMA TCIF or TXE/TXFNF, indicates completed line transmission. Clear stale TC before starting a new operation; enable TCIE only for the final drain phase. The chosen STM32CubeG0 HAL/LL/direct-register adapter must preserve these semantics. HAL versus LL/register-level implementation and SDK revision remain open decisions.

The board designer must confirm pin mux, USART instance, DMA/DMAMUX channel allocation, timer availability, peripheral clocks and logic-level compatibility. If THVD1450 VCC is 5 V, verify R-to-MCU pin tolerance against DS13560; do not assume every pin is 5 V tolerant. Consult ES0548 errata for the actual silicon revision before implementing the adapter.

## 11. Verification gates

| Gate | Required evidence |
| --- | --- |
| API review | Defined ownership, supported modes, valid arguments, status/event contracts |
| Host tests | All mode pairs and wiring profiles; no side effects on rejection; timing quantization and wrap; simultaneous/stale/error events; multiple instances |
| Transport tests | IT/DMA abstract backend; early DMA completion; late or missing TC; timeout/abort races; failed quiescence and retained buffers |
| RX tests | Ring wrap/overflow, local echo isolation, disabled receiver handling, concurrent producer/consumer behavior |
| STM32 hardware tests | GPIO power-up, DE/nRE, D/R, differential A-B waveforms; first/last bit integrity, receiver readiness, turnaround and interrupt jitter |
| Release gate | Measured supported baud range and turnaround; documented clock/wiring/backend configuration; no claim of untested performance |

Use [requirements.md](requirements.md) IDs FR-001–013, TR-001–007, SW-001–007, HW-001–005 as traceability baseline. Initial core and portable transport host tests passed locally; full coverage, exact-checkout CI and hardware verification remain separate gates.

## 12. Outstanding decisions

- Exact USART, GPIO pinout, THVD1450 supply voltage, RCC clock tree and target baud range.
- STM32CubeG0 HAL versus LL/direct-register adapter, SDK/toolchain versions and IRQ priorities.
- Maximum main-loop service interval, timing margins and timeout values for the target protocol.
- RX ring capacity and whether circular RX DMA ships in the initial adapter release or a follow-up; TX IT and DMA are both v1 commitments.
- MIT copyright holder and standalone LICENSE file.
- Transport implementation review, RX ring backend and build system.

## References

1. Texas Instruments, [THVD14xx datasheet](https://www.ti.com/lit/ds/symlink/thvd1450.pdf), SLLSEY3E, revised May 2019, §§6, 7.4, 7.7, 7.8, 9.4.1.
2. STMicroelectronics, [STM32G0B1 datasheet](https://www.st.com/resource/en/datasheet/stm32g0b1cb.pdf), DS13560 Rev 6, timer feature comparison and §3.18.2.
3. STMicroelectronics, [STM32G0x1 reference manual](https://www.st.com/resource/en/reference_manual/rm0444-stm32g0x1-advanced-armbased-32bit-mcus-stmicroelectronics.pdf), RM0444 Rev 6, RCC, TIM2, GPIO, DMA/DMAMUX and USART (pp. 995–996, 1026–1027).
4. STMicroelectronics, [STM32G0B1CB product documentation](https://www.st.com/en/microcontrollers-microprocessors/stm32g0b1cb.html#documentation), including ES0548 errata (review required for actual silicon revision).
5. ISO/IEC 9899:2011, C language, unsigned integer arithmetic and memory model.

## Core implementation notes

The owner calls process to execute one normal GPIO step or finalize a transition. Tied release confirmation may conservatively wait for RX readiness. A fault after a successful force_release defers the terminal record until the disable guard expires; recovery remains busy until the guard and event consumption are complete. A failed force_release reports unknown bus state immediately. The port tick_max_hz must be at least the nominal 1 MHz and bound the actual frequency. The core now implements abort_to_rx (API 09), which supersedes uncommitted mode transitions, releases DE immediately in owner context, waits disable/RX guards and prevents restart of cancelled TX. get_binding_info (API 10) exposes port identity, control profile and event occupancy. The transport must independently stop UART/DMA and confirm buffer quiescence. See TRANSPORT_API.md §3. See [host tests](../tests/README.md).
