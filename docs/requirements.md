# THVD1450 Driver Requirements

**Status:** Initial engineering baseline (proposed; not implemented or validated)
**Device:** Texas Instruments THVD1450
**Reference:** TI SLLSEY3E, May 2018, revised May 2019
**Scope:** Portable embedded C transceiver control and UART integration

The terms SHALL and SHOULD describe project requirements and recommendations, not additional guarantees from TI. Datasheet facts are identified separately from software design decisions. Requirement identifiers are stable for future API design and test traceability.

## 1. Hardware baseline

The THVD1450 is a half-duplex RS-485 transceiver without a software-accessible register interface. It accepts a single-ended driver input D and provides a single-ended receiver output R. DE is active high; /RE is active low. The maximum device signaling rate is 50 Mbps; this is not a guaranteed MCU UART or application throughput.

| Parameter | Value | Datasheet reference |
| --- | --- | --- |
| Recommended VCC | 3.0–5.5 V | §7.4 |
| Logic input low | 0–0.8 V | §7.4 |
| Logic input high | 2 V–VCC | §7.4 |
| Receiver output high, minimum at -8 mA | VCC - 0.4 V | §7.7 |
| Receiver output low, maximum at 8 mA | 0.4 V | §7.7 |
| DE internal bias | 2 MΩ pull-down | §6 |
| /RE internal bias | 2 MΩ pull-up | §6 |
| Bus common-mode operating range | ±15 V | §7.4 |
| Standby current, maximum | 1 µA (specified no-load conditions, D open) | §7.7 |
| Receiver failsafe | High output with receiver enabled and open, shorted, or idle terminated bus | §9.4.1 |

The failsafe state is not a fault indication; firmware cannot distinguish those three bus conditions from R alone.

### 1.1 Functional modes

| Logical mode | DE | /RE | Bus driver | Receiver output |
| --- | :---: | :---: | --- | --- |
| RX | 0 | 0 | High impedance | Enabled |
| TX | 1 | 1 | Enabled | High impedance |
| TX_ECHO | 1 | 0 | Enabled | Enabled |
| STANDBY | 0 | 1 | High impedance | High impedance |

Derived from §9.4.1, Tables 1 and 2. TX_ECHO is local bus observation, not full duplex, automatic collision detection, or guaranteed collision detection.

### 1.2 Supported wiring profiles

| Profile | Reachable modes |
| --- | --- |
| Independent DE and /RE control | RX, TX, TX_ECHO, STANDBY |
| DE and /RE tied together | RX, TX |
| /RE permanently low; DE controlled | RX, TX_ECHO |

Supporting all three profiles is a proposed software requirement. Only profiles actually implemented and tested may be advertised as supported. A tied-pin transition is not identical to either datasheet enable test with the other control pin held fixed.

## 2. Switching characteristics

Maximum values from §7.8, under the corresponding datasheet test conditions:

| Symbol | Operation | Condition | Maximum |
| --- | --- | --- | ---: |
| tPZH, tPZL | Driver enable | /RE = 0 | 50 ns |
| tPZH, tPZL | Driver enable | /RE = VCC | 10 µs |
| tPHZ, tPLZ | Driver disable | Figs. 23–24 | 25 ns |
| tPZH(1), tPZL(1) | Receiver enable | DE = VCC | 110 ns |
| tPZH(2), tPZL(2) | Receiver enable | DE = 0 | 14 µs |
| tPHZ, tPLZ | Receiver disable | Fig. 26 | 28 ns |
| tPHL, tPLH | Driver propagation | RL = 54 Ω, CL = 50 pF | 20 ns |
| tPHL, tPLH | Receiver propagation | CL = 15 pF | 40 ns |

Do not substitute typical values for worst-case design limits. The enable-time specifications depend on the other enable signal and whether the device must wake from shutdown. Simultaneous transitions are not independently characterized in this table.

Proposed conservative initial software guards for enable transitions are 10 µs for TX and 14 µs for RX, rounded upward to the available timer resolution and with any necessary platform margin. These are engineering starting points, not a datasheet guarantee for uncharacterized simultaneous transitions. Reduced guards require a defined, supported pin sequence and hardware verification. No universal end-to-end turnaround bound is claimed.

## 3. Functional requirements

| ID | Requirement |
| --- | --- |
| FR-001 | The driver SHALL initialize the transceiver with DE inactive and prevent unintended bus driving during GPIO initialization. The default operational mode after successful initialization SHALL be RX. |
| FR-002 | The driver SHALL represent logical operating modes independently of physical GPIO polarities. |
| FR-003 | The driver SHALL reject modes not supported by the configured wiring profile without changing pin state. |
| FR-004 | The driver SHALL sequence mode changes according to the wiring profile and required timing guards. |
| FR-005 | The driver SHALL distinguish a requested mode from a mode ready for use, or make mode changes synchronous until the required readiness delay has elapsed. |
| FR-006 | The UART integration SHALL establish TX idle (mark/high) before enabling the bus driver and SHALL not start data until the driver-enable guard has elapsed. |
| FR-007 | The UART integration SHALL keep DE active until the last stop bit has physically completed and any required driver propagation margin has elapsed; DMA completion or a transmit-register-empty event alone SHALL NOT count as transmission completion. |
| FR-008 | After transmission, the integration SHALL release the bus by deasserting DE and restore the configured receive mode before reporting RX readiness. |
| FR-009 | The integration SHALL account for receiver output high impedance when /RE is high and shall not expose transition artifacts or local echo as valid remote payload without an explicit application policy. |
| FR-010 | The driver SHALL support multiple independently configured instances without shared mutable global state. |
| FR-011 | Initialization, invalid configuration, unsupported modes, busy operations and detectable platform failures SHALL have defined outcomes. Timeout and abort behavior SHALL be explicitly documented before asynchronous UART integration is released. |
| FR-012 | An explicit abort policy SHALL prioritize eventual bus release; an abort may truncate a frame and SHALL NOT be reported as successful transmission. |
| FR-013 | The driver SHALL NOT claim to detect physical bus shorts, disconnection, overtemperature, or collisions using only the enable pins or receiver failsafe level. |

## 4. Timing and execution requirements

| ID | Requirement |
| --- | --- |
| TR-001 | Timing guards SHALL use an elapsed-time mechanism or another platform mechanism with a documented lower-bound delay guarantee; an uncalibrated loop is not sufficient. |
| TR-002 | Timer quantization SHALL round minimum delays upward, never downward. Time calculations SHALL avoid overflow and define counter-wrap behavior where applicable. |
| TR-003 | Readiness SHALL be measured relative to actual or conservatively bounded GPIO transitions, not solely the time a software request was queued. |
| TR-004 | The port SHALL identify the UART event that guarantees physical completion of the final stop bit for the specific target. Stale completion events SHALL NOT terminate a new transmission. |
| TR-005 | Bus release and receiver-ready latency SHALL be characterized separately, including software, interrupt, GPIO, transceiver and timer delays. |
| TR-006 | Overlapping TX requests and incompatible mode changes SHALL be serialized or rejected. The implementation SHALL document thread/ISR usage and synchronization responsibilities. |
| TR-007 | The integration SHALL document how RX remains usable when the receiver is disabled, including suitable input bias or UART gating and handling of stale data and errors. |

A peer response must not be assumed to arrive after the local receiver has become ready. Protocol turnaround constraints are the responsibility of the application and must be checked against measured system latency.

## 5. Software architecture

| ID | Requirement |
| --- | --- |
| SW-001 | The driver core SHALL be written in portable C and SHALL NOT include MCU-vendor HAL or RTOS headers. |
| SW-002 | GPIO and timing services SHALL be provided through one documented application-owned port header. UART services SHALL remain logically separable and optional. The application SHALL implement the callbacks and configure its hardware; the library SHALL NOT supply MCU-specific peripheral drivers. |
| SW-003 | The core SHALL NOT allocate dynamic memory; instance storage SHALL have a documented owner and lifetime. |
| SW-004 | Public symbols SHALL use a consistent thvd1450 prefix. Inputs and state transitions SHALL have documented contracts and error behavior. |
| SW-005 | The core SHALL be testable on a host using mocked platform operations. |
| SW-006 | The library SHALL NOT implement Modbus addressing, framing, CRC, retransmission, or bus arbitration in its transceiver core. The application owns permission to drive the shared bus. |
| SW-007 | The chosen C standard, blocking/nonblocking API, timer interface, concurrency model and first MCU adapter SHALL be established in the API design phase. |

## 6. Board integration requirements

These are integration constraints, not functionality that software can enforce.

| ID | Requirement |
| --- | --- |
| HW-001 | The board designer SHALL verify MCU/transceiver logic-level compatibility, especially R into a 3.3 V MCU when the transceiver is powered at 5 V. |
| HW-002 | DE SHALL have a defined inactive level during MCU reset and boot. /RE bias SHALL be consistent with the wiring profile. External bias may be needed for robust power-up and EMC behavior. |
| HW-003 | A 100 nF ceramic supply bypass capacitor SHOULD be placed close to VCC/GND per §11. |
| HW-004 | Bus termination SHALL match the cable characteristic impedance at the two ends of the trunk where parallel termination is used; stub lengths and signaling rate SHALL be evaluated per §10.2. |
| HW-005 | Required ESD, EFT and surge performance SHALL be verified at system level. Device-level ESD ratings are not proof of system compliance. |

## 7. Verification plan

| Test ID | Method | Acceptance criteria | Traceability |
| --- | --- | --- | --- |
| UT-001 | Host GPIO mock | Correct DE and /RE levels for every supported mode and profile | FR-001–004 |
| UT-002 | Host GPIO mock | Unsupported modes cause no GPIO changes | FR-003 |
| UT-003 | Mock time source | TX and RX cannot report readiness before configured minimum guards; rounding and wrap tested where applicable | FR-005–006, TR-001–003 |
| UT-004 | Mock UART | DMA completion, stale UART events and TX-register-empty events do not release DE before physical completion | FR-007–008, TR-004 |
| UT-005 | Host fault injection | Invalid inputs, busy requests, supported timeout/abort paths and platform errors obey documented contracts | FR-011–012, TR-006 |
| UT-006 | Multiple mock instances | Operating one instance does not mutate another | FR-010, SW-003 |
| HIL-001 | Oscilloscope at DE, /RE, D, A/B and R | No unintended bus drive during startup; first bit and final stop bit are intact; measure enable/disable and receiver readiness | FR-001, FR-006–009, TR-005, HW-002 |
| HIL-002 | Two communicating nodes | No loss or corruption at minimum supported application turnaround, including wake from standby and each supported wiring profile | FR-004–009, TR-005–007 |
| HIL-003 | Target stress tests | Supported baud-rate range, interrupt load and repeated transfers meet documented timing and data integrity criteria | TR-005–006 |
| HIL-004 | Receiver failsafe tests | R is high under datasheet open, shorted and idle bus conditions with receiver enabled; no unsupported fault diagnosis | FR-013 |
| HIL-005 | Hardware inspection and measurement | Supply, logic compatibility, termination and protection meet the board requirements | HW-001–005 |

Tests are planned, not executed. The hardware matrix, quantitative system latency targets, baud-rate range, error handling and environmental coverage remain to be defined against the actual MCU and board.

## 8. Out of scope and open decisions

- No claim of production readiness or tested 50 Mbps UART throughput.
- No register configuration, automatic baud detection, physical fault diagnosis, or protocol stack.
- No mandatory RTOS, DMA, or interrupt implementation in the initial transceiver core.
- No assumed MCU family, GPIO wiring profile, timer precision or target UART baud rate.
- License selection and first supported target are pending.
- The API design must resolve the execution model, mode transition sequencing, error and timeout contracts before implementation.

## References

- [TI THVD1450 product page](https://www.ti.com/product/THVD1450)
- [TI THVD14xx datasheet](https://www.ti.com/lit/ds/symlink/thvd1450.pdf), SLLSEY3E baseline: §6 (p. 5), §7.4 (p. 9), §7.7 (p. 10), §7.8 (p. 11), §8 (pp. 16–17), §9.4.1 (p. 19), §10 (pp. 22–27), §11 (p. 28), §12 (p. 29).

## Hardware automatic direction extension (approved scope; initial implementation available)

| ID | Requirement |
| --- | --- |
| FR-014 | The optional transport SHALL distinguish software direction ownership from peripheral automatic direction ownership and initially support hardware auto only for tied DE/nRE. |
| FR-015 | Hardware auto SHALL start UART without software DE assertion or a software TX-ready prerequisite. The application SHALL guarantee peripheral assertion and hold timing. |
| FR-016 | Hardware-auto completion SHALL require final wire completion, stable inactive direction, elapsed RX/disable guards, quiescence and remote acceptance. |
| FR-017 | Hardware-auto abort SHALL retire TX sources and establish inactive direction independently of buffer quiescence; failed evidence SHALL be reported conservatively. |
| TR-008 | Inadequate hardware timing capability SHALL be rejected before transmission; no silent saturation or fallback. |
| SW-008 | Hardware auto SHALL use the single application-owned port contract without MCU-specific code or dummy GPIO callbacks. Existing software behavior SHALL be preserved. |

See [HARDWARE_AUTO_DE.md](HARDWARE_AUTO_DE.md) for detailed design and test IDs.
