# Host verification

Run from the repository root with GCC or Clang:

```sh
for suite in core transport; do
    extra=""
    if [ "$suite" = transport ]; then extra=src/thvd1450_transport.c; fi
    cc -std=c11 -Wall -Wextra -Wpedantic -Wconversion -Wsign-conversion -Werror \
        -fsanitize=address,undefined -g -Isrc \
        src/thvd1450.c $extra tests/test_${suite}.c \
        -o "/tmp/thvd1450_${suite}"
    "/tmp/thvd1450_${suite}" || exit 1
done
```

Keep assertions enabled; do not define NDEBUG. Remove sanitizer flags only if
the host compiler does not support them. The host mock cannot model physical
RS-485 switching, true ISR/DMA concurrency, MCU latency or electrical behavior.

## Core coverage

24 supported directed mode pairs including self-transitions; 8 unsupported
requests; 63 abort checkpoints; guard boundaries and rollover, post-write
timestamps, clock tolerance, overflow rejection, invalid configuration,
event retention, failed release and failed RX restoration, idempotent abort,
binding metadata and independent core instances.

## Transport coverage

9 backend/profile combinations (three simulated UART backend classes and
three control profiles); 10 cancellation/timeout paths across the five
normal TX states; early feed completion, stale generation, final wire TC,
hold timing across wrap, independent quiescence, precedence of abort/error/
timeout, partial start failure, stuck abort, retained buffer after failed
cleanup, explicit recovery, invalid binding, optional RX reader, preservation
of previously accepted RX and coalesced RX notifications, failed event mailbox.

The test backend is a deterministic UART simulation, not an actual STM32
IT/DMA/polling implementation or ring-buffer implementation. Actual ISR
races, hardware TC sequencing, circular DMA RX, measured turnaround, complete
representative STM32G0B1 tied Auto DE interrupt HIL is now recorded; full qualification remains outstanding. See [target evidence](../docs/HIL_STM32G0B1.md).

## Recorded local run

GCC 14.2.0 and Clang 17.0.0, strict C11 warnings as errors, ASan and UBSan:
both suites passed with both compilers. Core source and test and hardened
transport source and test blobs match the locally tested files. The local
headers contain equivalent declarations, not byte-identical copies of the
documented repository headers. CI on the exact checkout is a separate gate.

```text
mode pairs: 24; unsupported requests: 8
abort checkpoints: 63
THVD1450 core tests passed
transport tests passed: 9 backend/profile pairs, 10 cancellation/timeout paths
```

## Unified port header regression

The port declarations were consolidated without changing callback signatures, core/transport source or test source. The previous exact-checkout CI passed ([run 47095403618](https://github.com/sajjadiam/thvd1450-driver/actions/runs/47095403618)); this refactor requires its own CI result. Application hardware integration remains separate.

## Minimal binding regression

The transport suite additionally covers a NULL clock_port, NULL has_events and NULL read_rx: initialization, idle RX event, normal TX with independent quiescence, and abort. Existing explicit clock mismatch rejection remains covered. CI for this change is separate from previous runs.

## Alpha preparation regression

The previous unified port and minimal-binding exact-checkout workflows passed (runs 47159213429 and 47161228971). The new test exercises two simultaneous transports with equal generation IDs, distinct backend/profile contexts, success on one and abort on the other. The CI now links the core suite without the transport object. New CI result is a separate gate; no hardware concurrency is modeled.

## Hardware automatic direction increment

Initial mock coverage: no GPIO core, clock-only binding, timing capability rejection, delayed direction release after matching TC, feed/stale events, initial guard boundaries across wrap, independent release and buffer failure evidence, explicit recovery, abort before start and active timeout. Run the existing transport suite; complete HA-001–HA-009 matrix and hardware HA-010 remain open. No target ISR/DMA or pin timing is simulated.

## Extended automatic-direction regression

Baseline run 47337781659 passed. Eight additional cancellation/timeout paths across TX_PREPARE, TX_ACTIVE, TX_HOLD_WAIT and RX_RECOVERY, and six extended scenarios: unretired sources, lost idle evidence, partial start, non-nominal upper clock/rollover, mixed owner instances, TC exactly at timeout. Also check that a serviced RX guard is not returned indefinitely while waiting for quiescence. These are deterministic host simulations; no electrical or true concurrent ISR guarantees. New CI pending at commit creation.
