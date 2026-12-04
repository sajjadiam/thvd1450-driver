# THVD1450 Driver

A portable embedded C driver project for the Texas Instruments THVD1450 half-duplex RS-485 transceiver.

![Language](https://img.shields.io/badge/language-C-blue)
![Interface](https://img.shields.io/badge/interface-RS--485-blue)
![Status](https://img.shields.io/badge/status-in%20development-orange)

> **Project status:** Preparing v0.1.0-alpha. Portable core and optional transport are implemented; the previous exact-checkout CI passed. Application hardware integration and HIL remain unvalidated. No release tag or production qualification is claimed.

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
        |                    Application-owned hardware callbacks
        v                                  ^
Optional transport --> Transceiver core --> thvd1450_port.h
                                           | (contract only)
                                           v
                               GPIO / Timer / UART / DMA
```

- **Driver core:** Transceiver mode control, transition sequencing, and timing requirements.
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
- [ ] Complete hardware-auto regression coverage and target validation
- [ ] Verify and publish the alpha release

## References

- [Texas Instruments THVD1450 product page](https://www.ti.com/product/THVD1450)
- [THVD14xx datasheet](https://www.ti.com/lit/ds/symlink/thvd1450.pdf) — design baseline: SLLSEY3E, revised May 2019; see Sections 6, 7.4, 7.8, 9.4.1, and 10.

## License

Released under the [MIT License](LICENSE).

This is an independent driver project and is not affiliated with or endorsed by Texas Instruments.

## Asynchronous transport contract

See [Transport API](docs/TRANSPORT_API.md) for generation-tagged UART events, physical TC, timeout/abort, RX acceptance and TX buffer ownership. The core cancellation extension and hardened transport source have initial passing host tests; see [host verification](tests/README.md) for the precise scope and limitations.

## Minimal application integration

Tied wiring needs only four core callbacks. Optional transport adds six required UART callbacks; has_events and read_rx can be omitted. The transport automatically uses the core clock if clock_port is NULL. See [porting guide](docs/PORTING_GUIDE.md) and [API review](docs/API_REVIEW.md).

## Release preparation

See [CHANGELOG.md](CHANGELOG.md) and the [alpha release checklist](docs/RELEASE_CHECKLIST.md). Hardware qualification is still open; no MCU-specific implementation is bundled.

## Hardware automatic direction (initial implementation)

Optional peripheral-controlled DE for tied DE/nRE now has a portable transport path and initial mock tests; no target hardware validation is claimed. See [design and verification plan](docs/HARDWARE_AUTO_DE.md). No STM32-specific library code or second port header will be added.

Hardware-auto extended regression covers representative fault paths and mixed direction ownership; see [test scope](tests/README.md). Hardware qualification remains separate.
