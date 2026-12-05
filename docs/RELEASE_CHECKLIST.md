# v0.1.0-alpha release checklist

**Status:** Candidate preparation, not a published tag or a production release.

## Portable library gate

- [x] C11 portable core and optional asynchronous transport
- [x] One application-owned port header
- [x] Prior exact-checkout host CI (GCC/Clang, ASan/UBSan), run 47161228971
- [x] MIT license text added; owner identifier used for copyright notice
- [x] Integration and porting documentation
- [x] Add transport multi-instance isolation regression and standalone core build
- [ ] Confirm latest exact-checkout CI for the new regression and build
- [ ] Review license attribution and candidate limitations
- [ ] Confirm extended hardware-auto regression CI and review representative HA-001–HA-009 coverage before tagging
- [ ] Create alpha tag/release explicitly after review

## Application and hardware verification

These are not library peripheral implementations. Record board revision,
MCU/toolchain versions, clock tolerance, UART framing, supply voltage,
wiring profile, termination, baud and owner service/IRQ load.

| Measurement | Acceptance evidence |
| --- | --- |
| Reset and initialization | DE remains inactive; no unintended bus drive |
| First bit | Data starts only after actual TX path readiness |
| Last stop bit | Normal release does not truncate last bit |
| Normal turnaround | Measure DE release and remote acceptance separately; earliest peer response fits RX window |
| Abort / timeout | No later DE assertion from superseded request; DMA buffer not reused before quiescence |
| Continuous RX | Record overflow/error reporting and loss policy |
| Clock/worst-load | Measure service latency and verify guard/timeouts including wrap and tolerance |
| Resource cost | Record handle sizes, linked Flash/RAM and stack; distinguish core-only and transport |

Use a scope/logic analyzer for D, R, DE, nRE and appropriate differential
A-B measurements. Simultaneous tied-pin switching is not independently
characterized by the datasheet enable tests. The default guards are
provisional; advertise only the baud profiles and timing scope actually evidenced by HIL.

## Resource measurement procedure

With the actual application compiler and linker flags, record
sizeof(thvd1450_handle_t), sizeof(thvd1450_port_t),
sizeof(thvd1450_transport_handle_t), sizeof(thvd1450_uart_port_t).
Use the map file or arm-none-eabi-size on separate otherwise-equivalent
core-only and transport builds. Include caller-owned descriptors and
application buffer storage separately. Stack high-water measurement and
worst-case process latency require actual execution. Do not infer target
RAM/Flash from host ABI or source-line count.

## Release policy

An alpha may be published after the portable gate passes with explicit
unvalidated-hardware limitations. Do not label it production-ready.
A stable target-supported release requires hardware evidence and the
remaining application-level concurrency/latency checks. Representative external
STM32G0B1 results and resource numbers are recorded in [target evidence](HIL_STM32G0B1.md).

Hardware-auto target verification (HA-010) is additionally required before claiming that profile is hardware-validated. See [design](HARDWARE_AUTO_DE.md).

### Recorded target evidence — 2026-12-05

- [x] Representative tied Auto DE interrupt TX/RX, stress and fault recovery at 115200.
- [x] Host matrix at 9600, 19200, 38400, 57600 and 115200.
- [x] Logic-side DE edge timing and 256-byte pulse width at 115200.
- [x] Linked Flash/RAM and partial static stack analysis.
- [ ] Lower-speed MCU counter/register evidence, full HA-010, stack high-water, WCET, physical bus release/R readiness and integrated-load qualification.

See [HIL report](HIL_STM32G0B1.md). No release tag or production acceptance is implied.
