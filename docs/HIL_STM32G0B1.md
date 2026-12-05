# STM32G0B1 hardware-in-the-loop validation

**Date:** 2026-12-05  
**Library baseline:** [353e793](https://github.com/sajjadiam/thvd1450-driver/commit/353e79347a6c56b03e8a5034649335af41059100)  
**Status:** Representative hardware verification passed for the tied DE/nRE, peripheral-owned Auto DE, interrupt-driven application profile. Alpha candidate; not production-qualified.

## 1. Scope and provenance

The integrator supplied host logs, debugger counter snapshots, Keil MAP/AXF and stack-usage reports, and oscilloscope readings from an external application bench. All six vendored library C/H files were verified to have identical Git blob hashes to the library baseline above. The bench firmware, private application repository and original binary artifacts are not distributed here. This is a recorded external HIL result, not a bundled STM32 port or independently reproducible CI hardware run. Exact ELF-to-source commit provenance was not embedded/proven. The library source was not modified for these tests.

- STM32G0B1CBT6, nominal 64 MHz USART/CPU clock; nominal 1 MHz application timer.
- THVD1450, tied active-high DE and active-low nRE input, 3.3 V logic/supply; USART5, oversampling 16, 8N1, hardware automatic DE.
- Interrupt-driven RXNE/TXE/TC/error handling, no runtime UART DMA or FIFO; HAL startup only. Application owns pin mux, timebase, IRQ, RX ring and diagnostics.
- Approximately 120 ohm termination at the tested board connector (119.7 ohm measured), external bias resistors not populated. Point-to-point host adapter; cable length, adapter type, environmental extremes and full measurement uncertainty were not recorded.
- Advanced bench: 512-byte RX ring (511 usable), caller-owned TX/RX payload buffers up to 256 bytes, stop-and-wait, six-byte test header followed by payload, complemented payload response. This is a test framing format, not Modbus or a production protocol.
- The backend uses independent TX-source quiescence and inactive-direction evidence (retired feeder, UART TC, DE pin readback low); abort stops feeding and allows queued UART data to drain. The portable transport independently gates buffer release, bus release and RX readiness.

## 2. Clean traffic and stress

All rows below passed host byte-for-byte response verification. The first legacy run and advanced runs use different harness revisions with identical portable library sources. The separate regression row is host-only.

| Scenario | Requests | Payload bytes each direction | Elapsed (s) | Bidirectional payload B/s |
| --- | ---: | ---: | ---: | ---: |
| Legacy 16 B, initial hardware regression | 1001 | 16016 | — | — |
| Legacy 16 B, separate regression | 1000 | 16000 | 15.141 | 2113.5 |
| Advanced length/pattern matrix, 10 ms host gap | 66 | 5478 | 1.917 | 5715.5 |
| Advanced stress, 10 ms host gap | 10000 | 827612 | 263.718 | 6276.5 |
| Advanced stress, zero configured host gap | 1000 | 82184 | 16.267 | 10104.6 |

All at 115200 baud. Zero configured host gap is not zero physical interframe delay. The matrix crosses lengths 1, 2, 15, 16, 17, 32, 64, 127, 128, 255, 256 with random, 00, FF, 55, AA and ramp patterns.

Initial legacy MCU counters: 1001 accepted/successful/TC transactions, 16016 valid RX/ring/processed/TDR bytes each, no reported RX hardware error, overflow, TX failure or fault in that run. An earlier framing error was observed before connector polarity/soldering corrections; its exact cause is unproven.

Advanced MCU counter snapshot (three advanced rows only, not the separate legacy run):

| Counter | Observed |
| --- | ---: |
| Accepted / successful TX / TC events | 11066 each |
| RX valid / RX IRQ / ring / processed bytes | 981670 each |
| TX TDR writes | 915274 |
| Parity / framing / noise / overrun errors | 0 each |
| Ring drops / discards / parser errors / TX failures / faults | 0 each |

Byte reconciliation: 915274 payload bytes + 6 × 11066 header bytes = 981670 RX bytes; total RX + TX = 1896944 bytes. Final state RX_IDLE, SUCCESS, buffer not owned, bus_release_confirmed and rx_ready true, cleanup_failed false. Observed payload throughput with zero host gap was about 87.7% of the nominal half-duplex 8N1 wire byte rate (11520 B/s), excluding headers. No CPU utilization or worst-case latency claim follows from throughput.

## 3. Baud-rate matrix

Each speed: 66 length/pattern cases, 5478 payload bytes each way, 10 ms configured host gap. The 115200 row is the same 66-case run in section 2, not an additional test.

| Baud | Expected BRR | Configured DEAT/DEDT sample counts | Elapsed (s) | Payload B/s | Evidence |
| ---: | ---: | --- | ---: | ---: | --- |
| 9600 | 6667 | 2 / 1 | 12.758 | 858.7 | Host PASS |
| 19200 | 3333 | 4 / 1 | 6.839 | 1602.1 | Host PASS |
| 38400 | 1667 | 7 / 1 | 3.885 | 2819.8 | Host PASS |
| 57600 | 1111 | 10 / 1 | 2.895 | 3784.0 | Host PASS |
| 115200 | 556 | 24 / 2 | 1.917 | 5715.5 | Host + MCU evidence |

330 matrix transactions, 54780 payload bytes combined. Lower-speed register readback and internal error-counter snapshots were not supplied; configured values are not measured values. Fault suite and scope readings are only verified at 115200. This is not a continuous baud range or a maximum reliable baud claim.

## 4. Fault injection and recovery (115200)

The first two attempts failed before fault admission (zero injection counters, two successful 16-byte TX responses). Evidence was consistent with a legacy/advanced mode mismatch, but the root cause was not conclusively established. The application harness fixed mode at build time and added a short framed preflight before sending long fault requests. No portable-library changes were needed.

Successful run: normal 256-byte ramp and short preflight, then the following scenarios without MCU reset:

| Scenario | Observed host behavior | MCU evidence |
| --- | --- | --- |
| Abort during TX | Correct truncated 13-byte prefix; next request passed | Abort injection counted |
| TX timeout | Correct truncated 13-byte prefix; next request passed | Timeout injection counted |
| Recovery | Correct truncated 13-byte prefix; next request passed | Fault and successful recovery counted |
| RX ring overflow | Next request passed | 768 injected bytes; 257 dropped, 511 discarded |
| UART overrun | Next request passed | ORE count 1 |
| UART break | Next request passed | FE count 1 |

Abort/timeout injection nominally occurs after 1 ms; 13-byte prefix is observed, not a bound on truncation or latency. Recovery deliberately withholds inactive-direction evidence to exercise cleanup failure and explicit recovery; it is not a physical stuck-DE fault. Overrun deliberately masks the UART IRQ; the overflow test pauses owner consumption.

MCU totals: 13 valid headers; 11 accepted TX, 8 success, 3 expected failures, 2 aborted, 1 timed out, 1 fault, 1 successful recovery, 0 failed recoveries, 6 resyncs, 0 parser errors. Each of five injection counters was 1. RX: 2658 IRQ counts, 2656 valid bytes = 2399 enqueued + 257 dropped; 2399 = 1888 parsed + 511 discarded. FE=1, ORE=1, parity/noise=0. TX: 1079 TDR writes = 1040 successful bytes + 3 × 13 truncated bytes, 8 normal TC IRQs. Abort disables TC IRQ and checks direction completion by polling. Final RX_IDLE/SUCCESS, buffer released, bus release confirmed, RX ready, cleanup_failed false. Counts describe one run, not exhaustive state-space or statistical reliability evidence.

## 5. Physical logic-side DE timing (115200)

Nominal USART clock 64 MHz, BRR=556, oversampling 16, DEAT=24, DEDT=2. Bit time = 8.6875 us, sampling period = 0.54296875 us. Owner reported oscilloscope edge readings at DE and D. The all-zero response makes the final stop-bit rising edge visible.

| Quantity | Nominal | Reported |
| --- | ---: | ---: |
| DE rising to first D falling (start bit) | 13.03125 us | 13.02 us |
| Last D rising (start of stop bit) to DE falling | 9.7734375 us | 9.78 us |
| DE hold after stop bit (inferred, not directly measured) | 1.0859375 us | 1.0925 us |
| DE high duration for 256 contiguous 8N1 bytes | 22.2541171875 ms | 22.2 ms |

The measurements agree with nominal register-derived timing at the reported display precision. Scope model, waveform capture, sample count and uncertainty budget were not supplied; differences must not be interpreted as nanosecond-accuracy measurements. Pulse width alone does not exclude short interbyte glitches. No direct differential A/B high-Z measurement, transceiver propagation/enable/disable characterization, R readiness measurement or worst-case peer turnaround has been established. Tied switching remains subject to board verification, not a guarantee inferred from separate datasheet conditions.

Reference calculations: assertion = DEAT × BRR/(16 × clock); hold = DEDT × BRR/(16 × clock); pulse width = assertion + 256 × 10 × BRR/clock + hold. See [hardware automatic direction](HARDWARE_AUTO_DE.md), ST [RM0444](https://www.st.com/resource/en/reference_manual/rm0444-stm32g0x1-advanced-armbased-32bit-mcus-stmicroelectronics.pdf) and TI [SLLSEY3E datasheet](https://www.ti.com/lit/ds/symlink/thvd1450.pdf).

## 6. Linked resources and static stack

External isolated advanced bench, Arm Compiler for Embedded 6.24. MAP/AXF and 18 .su reports supplied by integrator. Values are linked-image accounting, not standalone core-only or incremental production cost. No debug-section bytes counted as flash.

| Component | Flash bytes (Code+RO+RW) | Direct RAM bytes (RW+ZI) |
| --- | ---: | ---: |
| thvd1450.c | 1340 | 0 |
| thvd1450_transport.c | 3780 | 0 |
| Application STM32 port | 2360 | 830 |
| Advanced harness | 2928 | 840 |
| HAL | 4309 | 9 |
| Startup/system | 346 | 1540 |
| Arm runtime | 1376 | 96 |
| Generated/padding residual | 41 | 21 |
| **Total** | **16480** | **3336** |

Code/RO/RW/ZI = 15984/456/40/3296 B. RAM includes reserved 1024 B stack and 512 B heap; remaining static storage 1800 B. Caller-owned transport handle 124 B, UART handle 148 B, RX ring 512 B, payload buffers 256+256 B, port diagnostics 116 B, test report 136 B, snapshot 12 B. No malloc/free symbols observed in the linked image. Library+port flash 7480 B includes diagnostic/fault helpers and is not the marginal production cost. Library-owned static RAM is zero in this image; caller storage is required.

Selected compiled stack frames (bytes): main 80, clock config 120, port init 80, consume_event 48, transport init_auto_de 48, process 56, cleanup 64, fail_cleanup 32, read 32, backend read_rx 32, send 24, USART ISR 20, SysTick 8. Example main/read/read_rx chain 144 B; main/process/cleanup/fail_cleanup chain 232 B before callbacks. USART ISR disassembly: 404 bytes, no BL/BLX, 20 B software frame plus 32 B architectural exception frame and possible 4 B alignment. These are partial static chains, not complete stack bounds or measured stack high-water. RX critical section protects one byte, not the full buffer copy. No ISR 64-bit division observed. Actual execution time and IRQ nesting require target measurement.

Artifact SHA-256 identifiers retained for traceability (artifacts not distributed):
- AXF: `11731faebf798d361fd36b399541a95b31280c17c5711ed3662083ebf4364fb6`
- MAP: `46cbb9e83d7fd34640a52bcb51eb1198bd1bf09fa8454940aad5a6579985e60c`
- Stack-report ZIP: `93c3c09b9b07c72b1ee049a275df582de33ff5673f1c12eaaf32f476f365938a`

## 7. Acceptance boundary

Representative tied Auto DE interrupt HIL: clean TX/RX, stress, fault/recovery, five discrete baud profiles (lower four host evidence only), nominal DE edge timing and resource accounting passed in the documented setup. HA-010 is partially evidenced, not fully closed. No result here qualifies software DE wiring profiles, actual DMA/polling concurrency, all abort states, startup glitch capture, physical bus high-Z/R turnaround, interbyte glitch-free operation, clock/environmental corners, MCU stack high-water, IRQ WCET, integrated real-time load, EMC or production operation. The library remains an untagged alpha candidate. Retain the interrupt backend for evaluation; DMA is a separate application decision based on measured concurrent load, latency and starvation, not this throughput alone.

See [release checklist](RELEASE_CHECKLIST.md) for remaining gates.
