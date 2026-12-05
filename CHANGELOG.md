# Changelog

## Unreleased — v0.1.0-alpha candidate

- Portable C11 THVD1450 core: tied, independent and DE-only controls,
  non-blocking mode sequencing, timing guards, emergency release and recovery.
- Optional asynchronous UART transport with zero-copy TX, operation IDs,
  physical completion, timeout, abort and independent buffer ownership.
- Unified application-owned hardware contract; no bundled MCU driver.
- Host regression suites and GCC/Clang sanitizer CI; application integration
  documentation and MIT license.

Known limitations: representative tied Auto DE interrupt HIL is recorded; full hardware timing, actual DMA/polling concurrency, integrated-load RX/IRQ behavior, stack high-water and board qualification remain open. No stable binary ABI or production readiness is claimed. Not yet tagged.

### In development (initial implementation)

- Hardware automatic direction for tied DE/nRE: explicit ownership, hardware timing capability checks, independent release and buffer evidence. See [design](docs/HARDWARE_AUTO_DE.md). Initial portable automatic path and mock regression added; complete coverage and hardware validation remain pending.

- Extended automatic-direction regression: cancellation matrix, mixed instances, lost direction evidence, clock-bound/rollover and partial start. Corrected stale guard deadline and retry of release after lost evidence. Hardware qualification remains open.

### Hardware evidence — 2026-12-05

- Recorded [STM32G0B1 HIL](docs/HIL_STM32G0B1.md): clean transfers, stress, fault/recovery, five discrete baud profiles, logic-side DE timing and linked resources on the unchanged 353e793 library baseline. Documentation only; no new API, implementation change or release tag.
