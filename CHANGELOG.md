# Changelog

## Unreleased — v0.1.0-alpha candidate

- Portable C11 THVD1450 core: tied, independent and DE-only controls,
  non-blocking mode sequencing, timing guards, emergency release and recovery.
- Optional asynchronous UART transport with zero-copy TX, operation IDs,
  physical completion, timeout, abort and independent buffer ownership.
- Unified application-owned hardware contract; no bundled MCU driver.
- Host regression suites and GCC/Clang sanitizer CI; application integration
  documentation and MIT license.

Known limitations: hardware timing, actual ISR/DMA concurrency, RX integration,
target resource measurements and board validation remain unverified. No
stable binary ABI or production readiness is claimed. Not yet tagged.

### In development (initial implementation)

- Hardware automatic direction for tied DE/nRE: explicit ownership, hardware timing capability checks, independent release and buffer evidence. See [design](docs/HARDWARE_AUTO_DE.md). Initial portable automatic path and mock regression added; complete coverage and hardware validation remain pending.

- Extended automatic-direction regression: cancellation matrix, mixed instances, lost direction evidence, clock-bound/rollover and partial start. Corrected stale guard deadline and retry of release after lost evidence. Hardware qualification remains open.
