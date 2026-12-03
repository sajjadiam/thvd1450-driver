# Core host tests

From the repository root, using GCC or Clang:

```sh
cc -std=c11 -Wall -Wextra -Wpedantic -Wconversion -Wsign-conversion -Werror \
    -Isrc src/thvd1450.c tests/test_core.c -o /tmp/thvd1450_test
/tmp/thvd1450_test
```

For host toolchains supporting AddressSanitizer and UndefinedBehaviorSanitizer, add
`-fsanitize=address,undefined -g`. Keep assertions enabled (do not define NDEBUG).

Coverage: all 24 supported directed mode pairs including self-transitions, 8
unsupported requests, guard boundaries and rollover, post-write timestamps,
clock tolerance and overflow rejection, invalid configuration, event retention,
fault release success/failure, explicit RX recovery, and independent instances. The suite also
covers 63 abort checkpoints across supported transitions and initialization, two-stage abort
guards, repeat-abort idempotency, retained events, failed release and failed RX restoration,
and binding metadata.

The mock is single-threaded. It does not validate UART/DMA, ISR races, real
transceiver switching, timing on STM32, or physical bus release. Tied control
requires HIL validation. Core cancellation/release is implemented; transport and UART abort remain unimplemented.

Core and cancellation local verification used GCC and Clang with strict warnings and ASan/UBSan
against equivalent copies of the published header declarations. Use the command
above to verify the exact checked-out repository; CI has not yet been configured.
