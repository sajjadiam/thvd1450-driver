# THVD1450 C11 Coding and Documentation Guidelines

**Scope:** All source files, tests and future contributions.
**Style baseline:** [DRV8701_lib — CODING_GUIDELINES.md](https://github.com/sajjadiam/DRV8701_lib/blob/main/docs/CODING_GUIDELINES.md). Device-specific rules are adapted to THVD1450; motor/PWM/fault-input behavior is not imported.

## 1. Language and portability

- ISO C11; portable core uses standard headers, explicit-width types, no vendor HAL/CMSIS/RTOS headers.
- No heap allocation, blocking delays, busy-waiting, unbounded processing or hidden global instance.
- Compile with `-std=c11 -Wall -Wextra -Wpedantic -Wconversion -Wsign-conversion -Werror` where practical; document exceptions.
- Avoid undefined behavior, unvalidated narrowing, implementation-dependent bitfield layout and needless abstractions.

## 2. Naming and formatting

| Kind | Convention |
| --- | --- |
| Public functions | thvd1450_ + snake_case |
| Private functions | static + thvd1450_ + snake_case |
| Types | thvd1450_..._t |
| Enum constants and macros | THVD1450_... |
| Fields and locals | snake_case; include units where relevant |
| Header guards | THVD1450_<FILE>_H |

- Four spaces, no tabs, final newline, no trailing whitespace.
- Prefer single-line signatures within 100 columns; otherwise one parameter per line, closing parenthesis on its own line.
- Maximum four parameters per function or callback; prefer one to three. Use cohesive parameter structures when needed.
- Function opening brace on a new line; control-flow braces on the same line as the statement.
- Prefer early returns, nesting <= 3 levels, functions under 40 logical executable lines; review above 60.
- Use const for read-only access and static for file-local helpers.

## 3. Documentation and source organization

- Document public types, enums, macros, functions and callback contracts with Doxygen in headers.
- Use concise one-line comments for obvious declarations; otherwise describe parameters, return values, state, units, timing, ownership, context and limitations.
- Every static function in a .c file needs a short purpose comment. Do not duplicate header Doxygen in implementations.
- Stable numbered API sections follow header order, using the DRV8701/AS608 pattern. Preserve existing API IDs when extending an interface; core process retains API 08 and stays last after the added APIs 09–10:

```c
/* =========================================================================
 * API 01: thvd1450_init
 * ========================================================================= */
```

- Shared helpers precede their first use; API-specific helpers precede the corresponding public function inside its section. Keep process physically last.
- No dummy or success-returning placeholders for unimplemented APIs.
- Keep all portable .c and .h files together in flat src/; tests and mocks in tests/; one hardware contract in src/thvd1450_port.h; hardware callback implementations in the consuming application; design documents in docs/. No include/ directory.
- Headers must compile independently and use include guards.

## 4. Non-blocking and concurrency

- Main/owner context owns portable state. ISR services hardware and publishes port-owned records, never application callbacks or core mutations.
- No internal scheduler, FIFO dispatcher, timer manager, or mandatory framework. The owner services process and may use pending/deadline hints.
- Port synchronization must be explicit; volatile alone is insufficient. Preserve interrupt mask state.
- Maintain requested, applied and ready state separately. Reject unsupported modes without GPIO writes.
- On port errors report uncertainty and attempt bus release; never claim measured electrical state from GPIO commands.
- Use the actual UART TC after final data, not DMA complete alone. Keep buffers valid until hardware quiescence is established.

## 5. Timing and testing

- Guard arithmetic uses checked integers, modulo-2^32 elapsed ticks, upper-bound clock frequency and one-tick phase margin.
- Reference TI SLLSEY3E sections 6, 7.8 and 9.4.1 for pin and timing facts; distinguish design margins and unvalidated tied-pin transitions.
- Every implemented behavior requires a corresponding test. Cover all modes and wiring profiles, unsupported requests, timing bounds and wrap, fault paths, multi-instance isolation, stale events, UART TC, abort and buffer ownership.
- Host tests use strict GCC/Clang warnings and sanitizers where available; hardware validation remains independent.

## 6. Review checklist

- [ ] ISO C11, strict warnings, self-contained headers.
- [ ] Four-parameter limit, numbered API sections, process last.
- [ ] Doxygen in headers; short comments on static functions.
- [ ] Flat src/ layout; tests in tests/.
- [ ] No blocking, heap, hidden state or unbounded operations.
- [ ] Explicit timing, ownership, error and ISR contracts.
- [ ] Tests for implemented behavior; datasheet references for hardware claims.

## References

- [DRV8701_lib style guide](https://github.com/sajjadiam/DRV8701_lib/blob/main/docs/CODING_GUIDELINES.md)
- [ISO C11 public draft N1570](https://www.open-std.org/jtc1/sc22/wg14/www/docs/n1570.pdf)
- [Doxygen documentation](https://www.doxygen.nl/manual/docblocks.html)
- [TI THVD1450 datasheet](https://www.ti.com/lit/ds/symlink/thvd1450.pdf)
