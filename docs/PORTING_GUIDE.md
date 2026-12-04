# Porting guide

The library is ISO C11, non-blocking, and board-independent. Only
[src/thvd1450_port.h](../src/thvd1450_port.h) defines hardware callbacks.
The application implements them. No HAL, LL, CMSIS, board configuration,
startup code, UART driver, DMA driver or timer driver is bundled.

## 1. Responsibility and lifetime

| Library | Application |
| --- | --- |
| Electrical mode and guard sequencing | Pin mux, reset bias, GPIO writes and supply compatibility |
| Optional transaction state, timeout, abort and events | UART/DMA transfer, IRQ service and atomic event mailbox |
| Readiness and release evidence | Actual clock, scheduling latency, physical verification |
| Buffer ownership contract | Buffer memory, RX ring, arbitration and protocol |

Keep handles, immutable port descriptors and contexts alive for the entire
binding. Use one serialized owner (main loop), no core or transport calls
from ISR. Do not copy live handles or share controlled peripherals between
instances. Existing vendor peripheral code may be reused unchanged where
its contracts suffice. Core-only users implement no UART callbacks.

## 2. GPIO/time table

| Callback | Application contract |
| --- | --- |
| init_safe | Establish RX levels safely; never pulse DE high, including recovery. Board initialization and reset bias remain application-owned. |
| set_dir | One physical write to tied DE/nRE; high TX, low RX. |
| set_de | Write physical DE for independent and DE-only wiring. |
| set_nre | Write physical active-low nRE for independent wiring. |
| force_release | Immediately attempt DIR low or DE low even after a failed write/init; never assert DE or wait on UART. |
| get_time_us | Read a free-running 32-bit nominal 1 MHz counter; no reset, freeze or clock changes during operation. |

All operations are bounded. Return PORT_OK only when commanded output is
established or its transition conservatively bounded before the time sample.
This is not electrical readback. Supply tick_max_hz >= 1000000 that bounds
actual clock frequency including tolerance. The library adds a phase tick
and rounds guard counts upward. Service before a full counter wrap.

| Wiring | Required writes | Modes |
| --- | --- | --- |
| Tied | set_dir | RX, TX |
| Independent | set_de, set_nre | RX, TX, TX_ECHO, STANDBY |
| DE-only (nRE low) | set_de | RX, TX_ECHO |

init_safe, force_release and get_time_us are always required. Unused writes
may be NULL. External DE bias must keep the bus released during reset.

## 3. Optional UART table

| Callback | Application contract |
| --- | --- |
| prepare_tx | Retire old IRQ/DMA sources and stale flags; establish TX idle high; associate new operation ID; no payload access. |
| start_tx | Start IT/DMA/polling once after core readiness; copy descriptor fields, not necessarily bytes. BUSY has no side effects; ERROR can leave active hardware. PENDING is invalid. |
| take_events | Atomically snapshot and consume generation-tagged TX and independent RX flags; sticky terminal/error notifications. |
| has_events | Optional bounded race-safe non-consuming hint; NULL for periodic service. |
| request_abort | Idempotently stop/retire feeder and IRQ sources; no waiting; callable after partial start. |
| query_quiescent | Positive proof no DMA/ISR can access this generation's buffer again; independent of TC and abort status. |
| configure_rx | Suppress new local/transitional bytes or open remote acceptance; preserve previously accepted bytes; no flush after opening. |
| read_rx | Optional bounded read from application-owned RX storage; NULL with max_rx_read zero if absent. |

Set max_tx_length to the actual backend limit. RX reader capacity and
synchronization are application responsibilities. PENDING operations are
retried by periodic service; keep them idempotent. Return codes and callback
details in the header are normative.

Publish TX_WIRE_DONE only after the final stop bit, never DMA TC, TXE,
FIFO empty or intermediate idle gaps. TX_FEED_DONE is diagnostic.
TX_ERROR wins over simultaneous completion; do not relabel old IRQs with a
new generation. Keep mailbox events sticky until consumed; volatile alone
is insufficient. Use appropriate target critical sections or proven
synchronization. Do not call portable APIs inside hardware callbacks.

## 4. Owner integration sequence

1. Configure board peripherals and stable timer using the application's
   chosen framework; establish safe reset and initial GPIO state.
2. Zero-initialize a core handle; populate the immutable port and config.
   Call thvd1450_init, periodically call thvd1450_process, and consume the
   RX MODE_READY event. On failure service fault guards and recover explicitly.
3. For core-only integration, request modes and wait for MODE_READY before
   using a path. Ensure D is idle high before TX; ensure physical UART
   completion before normal RX. Emergency abort may truncate a frame.
4. For optional transport, bind the ready core (event consumed), UART table and optionally the exact clock
   descriptor (NULL derives it from the core). Call transport_process instead of core_process
   from then on; consume RX_READY before send. Do not bypass exclusive binding.
5. Keep accepted TX bytes unchanged until a consumed matching terminal event
   confirms buffer_released. A timeout/fault alone is not permission to reuse.
   On failed cleanup, explicit recovery may later confirm release.
6. Continue periodic service even without IRQ events. Pending/deadline hints
   are optional scheduler aids, not a replacement for bounded service.

See [transport contract](TRANSPORT_API.md) for exact state and ownership rules.

## 5. STM32G0B1CBT6 example guidance (not a supplied adapter)

CubeMX may generate GPIO/UART/DMA/TIM/NVIC initialization in the application.
HAL GPIO writes and a running TIM2 counter can supply the core callbacks.
TIM2 is a candidate 32-bit counter: derive its actual kernel clock, configure
1 MHz nominal and ARR=0xFFFFFFFF, start it and account for tolerance.
For an actual 64 MHz timer kernel clock PSC=63; do not assume CPU clock equals
timer clock. Verify pin mux, input tolerance and board supply.

HAL_UART_Transmit_IT and HAL_UART_Transmit_DMA in normal DMA mode may be
used for start_tx. In STM32G0 HAL normal DMA TX, DMA completion arms final
UART TC handling; the final HAL_UART_TxCpltCallback can be mapped to WIRE_DONE
after verifying the exact SDK version and operation identity. Circular DMA
TX is not equivalent. The application owns callback routing, abort retirement,
RX policy, mailbox synchronization and buffer-quiescence verification.
HAL status alone is not proof of physical release or DMA quiescence.
Hardware USART DE must not also drive a line owned by this library.

## 6. Integration verification

Check power-up DE inactivity, all reachable modes, counter rollover,
first/last bits, normal/abort release, actual RX acceptance, IRQ latency,
DMA retirement and RX loss reporting on the target. Measure turnaround
under worst expected application load. The tied-pin simultaneous transition
is not independently guaranteed by TI's individual enable tests; validate
guard choices on hardware. No production baud-rate or latency claim is made.

References: [TI SLLSEY3E](https://www.ti.com/lit/ds/symlink/thvd1450.pdf)
sections 6, 7.8, 9.4.1; [STM32G0B1 documentation](https://www.st.com/en/microcontrollers-microprocessors/stm32g0b1cb.html#documentation);
[STM32G0 HAL UART source](https://github.com/STMicroelectronics/stm32g0xx-hal-driver/blob/master/Src/stm32g0xx_hal_uart.c).

## 7. Minimal integration

Core-only tied wiring requires four callbacks: init_safe, set_dir, force_release
and get_time_us. Independent wiring requires five. DE-only requires four.
An optional transport adds six mandatory UART callbacks. has_events and
read_rx are optional; leave max_rx_read zero if read_rx is NULL.
For a bare-metal periodic loop, omit the event hint and call process once
per loop iteration. Do not drain has_pending in an unbounded loop. The
transport binding can omit clock_port; the core is the timebase authority.

For a practical integration sequence, see [APPLICATION_INTEGRATION.md](APPLICATION_INTEGRATION.md).

## Hardware-auto direction

Hardware automatic DE is a separate direction owner, not RTS/CTS flow control. For tied DE/nRE it uses the optional transport without a GPIO core binding. Do not use the current software path with dummy callbacks or concurrent hardware DE. See [HARDWARE_AUTO_DE.md](HARDWARE_AUTO_DE.md) for timing and abort contracts. Supply thvd1450_auto_de_port_t with the existing UART descriptor, clock-only port, guaranteed minimum assertion/hold in ns and query_direction_idle. Call thvd1450_transport_init_auto_de with the tied timing policy, service process and consume RX_READY. No GPIO callbacks are needed. Application owns hardware DE configuration, initial RX suppression, safe abort and stable inactive direction evidence. Initial mock tests are not target validation.
