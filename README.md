# THVD1450 Driver

A portable embedded C driver project for the Texas Instruments THVD1450 half-duplex RS-485 transceiver.

![Language](https://img.shields.io/badge/language-C-blue)
![Interface](https://img.shields.io/badge/interface-RS--485-blue)
![Status](https://img.shields.io/badge/status-alpha%20candidate-orange)
[![Host C11 tests](https://github.com/sajjadiam/thvd1450-driver/actions/workflows/host-tests.yml/badge.svg?branch=main)](https://github.com/sajjadiam/thvd1450-driver/actions/workflows/host-tests.yml)

> **Project status — 2026-12-05:** Alpha candidate (host-verified; representative STM32G0B1 tied Auto DE interrupt HIL passed). See [target evidence](docs/HIL_STM32G0B1.md) for scope and remaining gates. The portable core, optional UART transport and hardware automatic DE path are implemented. The latest verified implementation is [dedc2d3](https://github.com/sajjadiam/thvd1450-driver/commit/dedc2d38332790efea3499c73b42ff9ca9e51cbf); its [GCC/Clang CI run #7](https://github.com/sajjadiam/thvd1450-driver/actions/runs/47344432788) passed. No v0.1.0-alpha release tag has been published. Intended for evaluation and application integration, not production-qualified use.

## Current implementation and verification status

| Capability | Implementation | Verification |
| --- | --- | --- |
| Software DE, tied DE/nRE | Available | Host regression passed |
| Software DE, independent DE/nRE | Available | Host regression passed |
| Software DE, DE-only (nRE held low) | Available | Host regression passed |
| Peripheral-owned automatic DE, tied DE/nRE | Available via `thvd1450_transport_init_auto_de()` | Host regression + representative STM32G0B1 interrupt HIL passed |
| Hardware automatic DE, independent or DE-only wiring | Not supported | Not applicable |
| Optional UART transport, timeout, abort and recovery | Available | Representative host regression passed |
| UART interrupt, DMA and polling | Application-provided backend contract | Interrupt HIL on STM32G0B1; DMA/polling target verification open; no bundled MCU driver |
| Multi-instance (including mixed direction ownership) | Available | Host isolation tests passed |
| Independent core build, C11 warnings, ASan/UBSan | Available | GCC/Clang CI passed |
| STM32G0B1CBT6 target integration and HIL | External isolated application bench | Representative tests passed; full qualification open |
| Target Flash/RAM/stack usage, worst-case latency and reliable baud rate | Linked resources and partial static stack recorded | Five discrete baud profiles passed host tests; WCET/high-water open |
| Final code review and alpha release | Pending | No published release tag |

The library has 21 public APIs, a single hardware contract header
(`thvd1450_port.h`), caller-owned handles and no heap, HAL, CMSIS or RTOS
dependency. The core can be built without the optional transport source.
API and handle layout may still change before a stable release; no binary
ABI compatibility is promised.

### Before using on real hardware

- The application must configure and own GPIO/pin mux, clocks, timer, UART,
  DMA, interrupts, RX buffering and protocol/bus arbitration.
- For hardware automatic DE, only tied DE/nRE is supported. Use an exclusive
  peripheral direction owner; do not combine software GPIO DE writes with
  automatic DE. Do not confuse automatic DE with RTS/CTS flow control.
- The application must guarantee actual assertion/hold timing, stable inactive
  direction and safe retirement of TX sources. UART TC, direction idle and
  buffer quiescence are distinct conditions.
- Default timing guards are provisional conservative policy values, not a
  measured guarantee for simultaneous tied-pin switching. Verify first/last
  bits, abort, RX turnaround, clock tolerance and worst-case service latency
  on the actual board. The device's 50 Mbps specification is not a verified
  system baud rate.
- Host mocks and sanitizers do not prove physical timing or actual ISR/DMA
  concurrency safety. Complete target validation before production use.

See [porting guide](docs/PORTING_GUIDE.md), [hardware automatic DE design](docs/HARDWARE_AUTO_DE.md),
[host test scope](tests/README.md) and [release checklist](docs/RELEASE_CHECKLIST.md).

## Overview

The THVD1450 converts single-ended digital signals to differential RS-485 bus signals and vice versa. It has no programmable register interface; its transmitter and receiver are controlled through the DE and active-low RE pins.

This project aims to provide a lightweight, platform-independent interface for transceiver control, deterministic direction switching, and integration with MCU UART peripherals without coupling the driver core to a vendor-specific HAL.

## Device specifications

| Parameter | Specification |
| --- | --- |
| Manufacturer | Texas Instruments |
| Device | THVD1450 |
| Interface | Half-duplex RS-485 |
| Supply voltage | 3.0–5.5 V |
| Maximum signaling rate | 50 Mbps |
| Operating ambient temperature | −40 to +125 °C |
| Operational bus common-mode range | ±15 V |
| Receiver input load | 1/8 unit load |
| Bus loading limit | Up to 256 unit-load-equivalent receivers of this type |
| Bus-pin ESD protection | ±18 kV IEC 61000-4-2 contact discharge |

These are device specifications, not measured driver performance. Achievable system throughput depends on the MCU, UART configuration, bus topology, cable, and signal integrity.

## Pin configuration

For the THVD1450DR (SOIC-8):

| Pin | Signal | Direction (relative to IC) | Function |
| --- | --- | --- | --- |
| 1 | R | Output | Receiver data; connect to MCU RX |
| 2 | /RE | Input | Receiver enable, active low |
| 3 | DE | Input | Driver enable, active high |
| 4 | D | Input | Driver data; connect to MCU TX |
| 5 | GND | Power | Ground |
| 6 | A | Bus I/O | Differential bus A |
| 7 | B | Bus I/O | Differential bus B |
| 8 | VCC | Power | Supply |

Verify logic-level compatibility between the MCU and transceiver, particularly when their supply voltages differ.

## Operating modes

| Mode | DE | /RE | Driver | Receiver |
| --- | :---: | :---: | --- | --- |
| Receive | 0 | 0 | Disabled | Enabled |
| Transmit | 1 | 1 | Enabled | Disabled |
| Transmit with local echo | 1 | 0 | Enabled | Enabled |
| Standby / shutdown | 0 | 1 | Disabled | Disabled |

The local echo mode is available with independent control of DE and /RE, or with /RE permanently low and DE controlled. If these pins are tied together to a single direction-control GPIO, only the receive and transmit modes above are directly available.

## Timing considerations

The direction-control implementation must account for the following datasheet maximum switching times (Section 7.8, revision SLLSEY3E):

| Transition | Condition | Maximum |
| --- | --- | ---: |
| Driver enable | /RE = 0 | 50 ns |
| Driver enable | /RE = VCC | 10 µs |
| Driver disable | Datasheet test conditions | 25 ns |
| Receiver enable | DE = VCC | 110 ns |
| Receiver enable | DE = 0 | 14 µs |
| Receiver disable | Datasheet test conditions | 28 ns |

The relevant enable delay depends on the actual pin transition sequence and shutdown state. GPIO and software overhead must also be considered.

During transmission, DE must remain asserted until the UART has physically transmitted the final stop bit. DMA completion or a transmit-data-register-empty event alone is not sufficient. Bus turnaround and receiver readiness must be validated on the target hardware.

## Architecture

```text
Application / protocol
        |
        +-- Core-only software DE --> Transceiver core --+
        |                                                |
        +-- Optional UART transport                      |
              +-- Software DE ------> Transceiver core --+
              +-- Hardware Auto DE (tied, no core) ------+
                                                         |
                                               thvd1450_port.h
                                                (contract only)
                                                         |
                                     Application-owned GPIO / Timer / UART / DMA
```

- **Driver core:** Software-owned transceiver mode control, transition sequencing, and timing requirements.
- **Optional transport:** UART transaction lifecycle, final wire completion, buffer ownership and recovery. Hardware Auto DE uses a peripheral-owned direction path without binding a GPIO core.
- **Application port:** GPIO, timebase and optional UART callbacks implemented by the integrator. Peripheral configuration, IRQs, DMA, RX storage and board pin selection belong to the application.
- **Protocol layer:** Framing, CRC, addressing, and bus arbitration remain outside the driver core.

The core is intended to avoid dynamic memory allocation and vendor-specific dependencies. The execution model is C11, bare-metal and non-blocking, with an owner-context state machine and ISR-produced UART events. The first target is STM32G0B1CBT6; IT and DMA TX are application-provided backend choices.

## Repository structure

```text
thvd1450-driver/
├── src/
│   ├── thvd1450.h
│   ├── thvd1450_port.h
│   ├── thvd1450_config.h
│   ├── thvd1450.c
│   ├── thvd1450_transport.h
│   └── thvd1450_transport.c
├── tests/
├── docs/
├── LICENSE
└── README.md
```

The library contains portable sources and a single hardware contract, `src/thvd1450_port.h`. No vendor-specific port implementation is shipped. Core-only users do not implement UART callbacks. See [porting guide](docs/PORTING_GUIDE.md), [architecture](docs/architecture.md) and [coding guidelines](docs/CODING_GUIDELINES.md).

## Getting started

```sh
git clone https://github.com/sajjadiam/thvd1450-driver.git
cd thvd1450-driver
```

Run the portable core and transport host tests as documented in [tests/README.md](tests/README.md). Implement the callbacks in your application according to the [porting guide](docs/PORTING_GUIDE.md) and [application integration guide](docs/APPLICATION_INTEGRATION.md).

## Development roadmap

- [x] Initialize repository documentation
- [x] Define driver requirements and architecture
- [x] Publish core C11 header contract
- [x] Define asynchronous transport API contract
- [x] Implement and test core cancellation/binding query extension
- [x] Implement asynchronous transport and initial host regression tests
- [x] Implement transceiver mode control and transition timing
- [x] Consolidate application-owned hardware contracts into one port header
- [x] Document port integration
- [ ] Validate application UART integration and safe transmit-to-receive turnaround
- [x] Add core host-side unit tests with mocked hardware interfaces
- [x] Add initial portable transport tests
- [ ] Complete transport coverage and application integration tests
- [ ] Validate timing and data integrity with a logic analyzer and oscilloscope
- [x] Document application integration (no bundled board firmware)
- [x] Add MIT license
- [x] Prepare alpha release checklist
- [x] Implement optional hardware automatic direction (tied DE/nRE)
- [x] Add extended hardware-auto regression and mixed-instance tests; host CI passed
- [ ] Complete final code review and remaining coverage gaps
- [x] Record representative STM32G0B1 Auto DE interrupt HIL, abort/recovery and logic-edge timing
- [ ] Complete target timing, concurrency and remaining hardware qualification
- [x] Record isolated target MAP/AXF and partial static stack evidence
- [ ] Measure stack high-water and worst-case latency under integrated load
- [ ] Verify and publish the alpha release

## References

- [Texas Instruments THVD1450 product page](https://www.ti.com/product/THVD1450)
- [THVD14xx datasheet](https://www.ti.com/lit/ds/symlink/thvd1450.pdf) — design baseline: SLLSEY3E, revised May 2019; see Sections 6, 7.4, 7.8, 9.4.1, and 10.

## License

Released under the [MIT License](LICENSE).

This is an independent driver project and is not affiliated with or endorsed by Texas Instruments.

## Asynchronous transport contract

See [Transport API](docs/TRANSPORT_API.md) for generation-tagged UART events, physical TC, timeout/abort, RX acceptance and TX buffer ownership. The core cancellation extension and both software and hardware-auto transport paths have passing host regression tests; see [host verification](tests/README.md) for the precise scope and limitations.

## Minimal application integration

Software DE with tied wiring needs four core callbacks. Optional transport adds six required UART callbacks; `has_events` and `read_rx` can be omitted. The software transport automatically uses the core clock if `clock_port` is NULL. Hardware Auto DE instead needs a clock-only descriptor, six UART callbacks and `query_direction_idle`, with no GPIO core or GPIO callbacks. See [porting guide](docs/PORTING_GUIDE.md) and [API review](docs/API_REVIEW.md).

## Release preparation

See [CHANGELOG.md](CHANGELOG.md) and the [alpha release checklist](docs/RELEASE_CHECKLIST.md). Representative target evidence is recorded in [STM32G0B1 HIL](docs/HIL_STM32G0B1.md); full hardware qualification remains open. No MCU-specific implementation is bundled.

## Hardware automatic direction

Use `thvd1450_transport_init_auto_de()` with `thvd1450_auto_de_config_t` and `thvd1450_auto_de_port_t`. The application configures active-high automatic DE, supplies guaranteed minimum assertion and hold delays in ns, and implements stable inactive-direction evidence. The transport rejects inadequate timing capabilities. Existing send, abort, recover, process and event APIs are shared by both direction paths.

Initial and extended host regression passed, including eight cancellation/timeout paths, representative partial-start and release failures, clock rollover, and mixed software/hardware instances. See [design and verification plan](docs/HARDWARE_AUTO_DE.md) and [test scope](tests/README.md). Hardware qualification remains separate.
