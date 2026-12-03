# Application integration

Use only the portable library files. The application owns the entire board
configuration, UART implementation, hardware events and all port callbacks.
See [PORTING_GUIDE.md](PORTING_GUIDE.md) for normative callback behavior.

## 1. Choose the integration level

| Build | Sources | Required application callbacks (tied wiring) |
| --- | --- | --- |
| Core only | src/thvd1450.c | 4 GPIO/time callbacks |
| Optional transport | src/thvd1450.c, src/thvd1450_transport.c | 4 GPIO/time + 6 UART callbacks |

Add src/ to the include path. Use ISO C11. No specific MCU header, RTOS,
HAL, timer or build system is required by the library. Source files can
be added directly to a CubeIDE project without generating library code.

## 2. Core-only configuration (tied DE/nRE)

The following is an application-side configuration fragment, not a supplied
hardware adapter. The application must define the named callbacks, initialize
its peripherals and keep the context and descriptors alive.

```c
#include "thvd1450.h"

static thvd1450_handle_t core;

/* The named functions and board_context are application-defined. */
static const thvd1450_port_t port = {
    .context = &board_context,
    .ops = {
        .init_safe = app_init_safe,
        .set_dir = app_set_dir,
        .force_release = app_force_release,
        .get_time_us = app_time_us
    },
    .tick_max_hz = APP_TICK_MAX_HZ
};

static const thvd1450_config_t config = {
    .control = THVD1450_CTRL_TIED,
    .timing = {
        .tx_enable_us = THVD1450_TX_ENABLE_MIN_US,
        .rx_enable_us = THVD1450_RX_ENABLE_MIN_US,
        .disable_us = THVD1450_DISABLE_MIN_US
    }
};
```

APP_TICK_MAX_HZ is an application-defined upper frequency bound, including
clock tolerance; do not blindly set it to the nominal 1 MHz. The configuration
uses provisional conservative timing minima; validate the real tied transition.

Call thvd1450_init(&core, &config, &port) once after peripheral setup.
A successful return accepts initialization, not immediate RX readiness.
If initialization reports ERROR_PORT, continue servicing the fault guard
and consume the fault event before explicit recovery. A rejected invalid
configuration must be corrected before initialization is retried.

## 3. Core-only main-loop sequence

| Step | Application action |
| --- | --- |
| Boot | Establish DE low; initialize core; call process periodically |
| RX ready | Consume MODE_READY/RX, then permit application RX |
| Send request | Ensure D idle high and suppress invalid/local RX; request TX |
| TX ready | Consume MODE_READY/TX, then start application UART transmission |
| TX physical completion | Wait for final stop bit and a conservative propagation/hold margin; request RX |
| RX ready | Consume MODE_READY/RX; reopen valid remote acceptance |
| Failure | Consume fault events; cancel with abort_to_rx when applicable; recover explicitly |

Do not start UART when a mode request merely returns OK. Call process once
per main-loop iteration; use take_event and check event status. Do not call
portable APIs from ISR. In core-only mode the application owns TX timeout,
hold timing, UART abort, buffer lifetime and RX acceptance. A failed
force_release means electrical bus state is unknown; never report release
as verified by firmware alone.

## 4. Optional transport

After the core reports RX-ready and its terminal event is consumed, bind
the preconfigured application UART descriptor.

```c
static thvd1450_transport_handle_t transport;

/* uart_port is the application-owned immutable UART descriptor. */
const thvd1450_transport_binding_t binding = {
    .core = &core,
    .uart = &uart_port
};

const thvd1450_transport_config_t tx_config = {
    .tx_mode = THVD1450_MODE_TX,
    .tx_hold_us = THVD1450_TX_HOLD_MIN_US,
    .cleanup_timeout_ticks = APP_CLEANUP_TIMEOUT_TICKS
};
```

Call thvd1450_transport_init and check its immediate status. From successful
binding onward, service only thvd1450_transport_process for this instance.
Consume RX_READY before requesting TX. A request descriptor contains
data, length and timeout_ticks; timeout is selected for the actual baud,
frame size and worst expected scheduling/turnaround. The caller owns bytes
and keeps them immutable until matching terminal buffer-release evidence.

Use take_event to handle TX_RESULT, RECOVERY_RESULT, FAULT and optional
RX_ACTIVITY. A failed TX may release the buffer or retain it depending on
quiescence. Never retry with the old buffer while still retained. The
application must grant bus ownership before a send; the library implements
no protocol framing or arbitration.

For STM32, generated CubeMX initialization and HAL IT/normal DMA may be
reused on the application side. Map the verified final physical TC
notification, not DMA feed completion, to WIRE_DONE. No STM32-specific
source is part of this repository.

## 5. Target verification

Use [RELEASE_CHECKLIST.md](RELEASE_CHECKLIST.md) for the application-side
oscilloscope, logic analyzer and resource measurements. This guide is
illustrative, not a complete firmware project; application callbacks,
hardware pin assignment, clock and protocol policy are intentionally absent.
