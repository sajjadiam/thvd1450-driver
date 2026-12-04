/**
 * @file thvd1450_port.h
 * @brief Application-owned GPIO, timebase and optional UART contracts.
 *
 * @details All operations execute in one serialized owner context and must be bounded and
 *     non-blocking. The application implements these callbacks and owns all peripherals.
 *     Core-only users need only the GPIO/time interface; UART operations are optional.
 */
#ifndef THVD1450_PORT_H
#define THVD1450_PORT_H

#include <stdbool.h>
#include <stddef.h>
#include <stdint.h>

/** @brief Synchronous hardware operation result. */
typedef enum {
    THVD1450_PORT_OK = 0, /**< Requested operation established. */
    THVD1450_PORT_ERROR /**< Operation failed; output may be unknown. */
} thvd1450_port_status_t;

/** @brief Physical control operations; all mandatory unless explicitly stated otherwise. */
typedef struct {
    /**
     * @brief Establishes a non-driving RX pin configuration safely.
     * @param[in,out] context Board-owned hardware context.
     * @return Operation outcome.
     * @note Set inactive output latch before enabling GPIO output. For independent wiring,
     *     establish DE low before nRE low; for tied wiring establish DIR low.
     *     If DE is already inactive, preserve that condition throughout the entire operation.
     * @warning Board reset/boot bias and exclusive hardware allocation are integrator duties.
     *     Must remain callable for explicit recovery after a failed initialization or write.
     */
    thvd1450_port_status_t (*init_safe)(void *context);

    /**
     * @brief Writes the shared DE/nRE physical level.
     * @param[in,out] context Board-owned hardware context.
     * @param[in] high True drives DIR high; false drives DIR low.
     * @return Operation outcome.
     * @note Required for tied wiring only; one physical write, never two separate writes.
     */
    thvd1450_port_status_t (*set_dir)(void *context, bool high);

    /**
     * @brief Writes physical DE; high enables the driver.
     * @param[in,out] context Board-owned hardware context.
     * @param[in] high Requested physical level.
     * @return Operation outcome.
     * @note Required for independent and DE-only wiring.
     */
    thvd1450_port_status_t (*set_de)(void *context, bool high);

    /**
     * @brief Writes physical nRE; low enables the receiver.
     * @param[in,out] context Board-owned hardware context.
     * @param[in] high Requested physical level.
     * @return Operation outcome.
     * @note Required for independent wiring only.
     */
    thvd1450_port_status_t (*set_nre)(void *context, bool high);

    /**
     * @brief Attempts to release the bus regardless of previous software pin state.
     * @param[in,out] context Board-owned hardware context.
     * @return Operation outcome; failure means bus state is unknown.
     * @note Must be usable after a failed init_safe or GPIO write. Establish DIR low for tied
     *     wiring or DE low for independent/DE-only wiring; do not assert DE.
     * @warning No UART, timer wait or application callback is permitted here.
     */
    thvd1450_port_status_t (*force_release)(void *context);

    /**
     * @brief Reads a nominal 1 MHz free-running modulo-2^32 counter.
     * @param[in] context Board-owned hardware context.
     * @return Current raw counter value, in nominal microsecond ticks.
     * @note Counter must not stop, reset or change frequency during active operation.
     *     Sample after successful physical output writes; establish ordering in the port.
     */
    uint32_t (*get_time_us)(void *context);
} thvd1450_port_ops_t;

/**
 * @brief Port descriptor retained by reference for the instance lifetime.
 * @note Successful GPIO writes must establish or conservatively bound the pin transition
 *     before returning. A successful write is not external electrical readback.
 */
typedef struct {
    void *context; /**< Board-owned context; may be NULL if operations permit. */
    thvd1450_port_ops_t ops; /**< Immutable operation table. */
    uint32_t tick_max_hz; /**< Upper bound on actual counter frequency, >= nominal 1 MHz. */
} thvd1450_port_t;


/* Optional UART transport interface; not required for transceiver-only use. */

/** @brief Backend operation outcome; semantics depend on the operation. */
typedef enum {
    THVD1450_UART_OK = 0, /**< Completed, or start_tx accepted. */
    THVD1450_UART_PENDING, /**< Accepted step still pending; retry idempotently. */
    THVD1450_UART_BUSY, /**< Not accepted; no side effects. */
    THVD1450_UART_ERROR /**< Failure; hardware activity may remain outstanding. */
} thvd1450_uart_status_t;

/** @brief Classification of the configured backend; not a runtime hardware command. */
typedef enum {
    THVD1450_UART_INTERRUPT = 0, /**< Interrupt-driven transfer. */
    THVD1450_UART_DMA, /**< DMA-assisted transfer with final USART TC handling. */
    THVD1450_UART_POLLING /**< Bounded non-blocking polling; application implementation. */
} thvd1450_uart_backend_t;

/** @brief RX delivery policy; local echo is not remote data. */
typedef enum {
    THVD1450_UART_RX_SUPPRESS = 0, /**< Discard new samples; preserve already queued remote data. */
    THVD1450_UART_RX_REMOTE /**< Deliver new remote samples after opening the receive window. */
} thvd1450_uart_rx_policy_t;

/** @brief Physical completion of the final stop bit of this transaction. */
#define THVD1450_UART_TX_WIRE_DONE UINT32_C(0x01)
/** @brief Fatal TX backend error; may coexist with WIRE_DONE. */
#define THVD1450_UART_TX_ERROR UINT32_C(0x02)
/** @brief DMA or other transfer feed completed; never a wire-completion indication. */
#define THVD1450_UART_TX_FEED_DONE UINT32_C(0x04)
/** @brief New remote data may be available; notification may be coalesced. */
#define THVD1450_UART_RX_DATA UINT32_C(0x01)
/** @brief At least one remote byte was lost due to ring capacity or DMA overwrite. */
#define THVD1450_UART_RX_OVERFLOW UINT32_C(0x02)
/** @brief Receiver error; consult backend diagnostics. */
#define THVD1450_UART_RX_ERROR UINT32_C(0x04)

/** @brief Borrowed descriptor; data remains caller-owned until quiescence is confirmed. */
typedef struct {
    const uint8_t *data; /**< Immutable byte buffer; DMA-accessible for a DMA backend. */
    size_t length; /**< Nonzero byte count, within max_tx_length. */
    uint32_t operation_id; /**< Nonzero transaction generation, copied unchanged to TX events. */
} thvd1450_uart_tx_t;

/**
 * @brief Atomic snapshot of pending hardware notifications.
 * @note TX flags relate to one generation; RX flags are independent and may be coalesced.
 *     Zero TX flags means tx_id is ignored. Fatal errors and wire completion are sticky until
 *     consumed; no unread TX terminal indication may be silently overwritten.
 */
typedef struct {
    uint32_t tx_id; /**< Generation associated with all tx_flags. */
    uint32_t tx_flags; /**< THVD1450_UART_TX_* bitmask. */
    uint32_t rx_flags; /**< THVD1450_UART_RX_* bitmask. */
} thvd1450_uart_events_t;

/** @brief Bounded backend operations; mandatory except has_events and read_rx. */
typedef struct {
    /**
     * @brief Prepare a new generation and establish UART TX idle high.
     * @param[in,out] context Backend-owned context.
     * @param[in] operation_id Nonzero generation for the upcoming transaction.
     * @return OK when prepared; PENDING for an accepted incomplete step; BUSY or ERROR.
     * @note Retire old hardware sources and stale flags before arming the new generation.
     *     No payload access or transmission is permitted. Repeated calls with the same ID
     *     must be idempotent; no old IRQ may be relabeled as the new generation.
     */
    thvd1450_uart_status_t (*prepare_tx)(void *context, uint32_t operation_id);

    /**
     * @brief Start sending after software TX readiness, or arm peripheral-owned automatic DE.
     * @param[in,out] context Backend-owned context.
     * @param[in] tx Borrowed descriptor; copy fields before returning.
     * @return OK if accepted; BUSY if not accepted without side effects; ERROR on failure.
     * @note With automatic DE, the peripheral must enforce assertion and hold timing for
     *     every transmitted bit; no software GPIO pre-enable is performed.
     * @warning PENDING is not valid here. ERROR may leave hardware accessing the data;
     *     the owner must still abort and establish quiescence before releasing it.
     */
    thvd1450_uart_status_t (*start_tx)(void *context, const thvd1450_uart_tx_t *tx);

    /**
     * @brief Atomically consume pending hardware events into an initialized snapshot.
     * @param[in,out] context Backend-owned context.
     * @param[out] events Output record; zero flags when no events exist.
     * @return OK or ERROR; on ERROR the record is not usable.
     * @note The port provides IRQ-safe synchronization. WIRE_DONE means final byte submitted
     *     and final stop bit completed, not an idle gap, TXE, DMA TC or FIFO empty alone.
     */
    thvd1450_uart_status_t (*take_events)(void *context, thvd1450_uart_events_t *events);

    /**
     * @brief Check whether an event snapshot contains work, without consuming it.
     * @param[in] context Backend-owned context.
     * @return True if events are pending.
     * @note Optional; NULL selects conservative periodic service. A supplied hint must be bounded
     *     and race-safe; polling backends may evaluate hardware status.
     */
    bool (*has_events)(void *context);

    /**
     * @brief Stop submission and initiate UART/DMA abort for the given generation.
     * @param[in,out] context Backend-owned context.
     * @param[in] operation_id Generation to retire; zero means initialization recovery.
     * @return OK, PENDING, BUSY or ERROR; no return value alone proves buffer quiescence.
     * @note Idempotent across retries; usable after partial prepare/start failures.
     *     Never re-enable DE or start a replacement TX. In automatic DE mode initiate
     *     direction release and inhibit old TX producers immediately, including partial starts.
     */
    thvd1450_uart_status_t (*request_abort)(void *context, uint32_t operation_id);

    /**
     * @brief Check whether all accesses to a transaction's TX bytes have ceased.
     * @param[in,out] context Backend-owned context.
     * @param[in] operation_id Generation to check; zero means no active transaction.
     * @param[out] quiescent True only if DMA/ISR/peripheral feeder cannot access the buffer again.
     * @return OK or ERROR; output invalid on ERROR.
     * @note Quiescence does not establish wire completion or bus release. A true result must
     *     remain true until a new explicit start. Retire associated completion producers before
     *     a later prepare_tx accepts another generation.
     */
    thvd1450_uart_status_t (*query_quiescent)(
        void *context,
        uint32_t operation_id,
        bool *quiescent
    );

    /**
     * @brief Establish the requested RX window policy.
     * @param[in,out] context Backend-owned context.
     * @param[in] policy Suppress or deliver remote data.
     * @return OK once policy is established; PENDING, BUSY or ERROR otherwise.
     * @note Idempotent; discard transitional/local samples while suppressed. Opening establishes
     *     a precise acceptance boundary; do not flush newly accepted bytes afterward.
     *     The board must handle high-impedance R and UART errors.
     */
    thvd1450_uart_status_t (*configure_rx)(void *context, thvd1450_uart_rx_policy_t policy);

    /**
     * @brief Optionally copy available remote bytes from a caller-backed backend ring.
     * @param[in,out] context Backend-owned context.
     * @param[out] data Destination; no overlap with ring storage.
     * @param[in] capacity Maximum bytes to copy, nonzero and within max_rx_read.
     * @param[out] count Bytes copied, including zero when empty.
     * @return OK or ERROR; count invalid on ERROR.
     * @note Optional; bounded by max_rx_read. No waiting or internal allocation.
     *     Synchronize producer/consumer indices and report overflow separately.
     */
    thvd1450_uart_status_t (*read_rx)(void *context, uint8_t *data, size_t capacity, size_t *count);
} thvd1450_uart_ops_t;

/** @brief Immutable backend descriptor retained while the transport is bound. */
typedef struct {
    void *context; /**< Board-owned UART/backend context. */
    thvd1450_uart_ops_t ops; /**< Operation table. */
    thvd1450_uart_backend_t backend; /**< Transfer implementation type. */
    size_t max_tx_length; /**< Nonzero maximum accepted byte count. */
    size_t max_rx_read; /**< Zero if read_rx is NULL; otherwise nonzero copy bound. */
} thvd1450_uart_port_t;

/** @brief Direction ownership; wiring topology is a separate property. */
typedef enum {
    THVD1450_DIRECTION_SOFTWARE = 0, /**< GPIO controlled by transceiver core. */
    THVD1450_DIRECTION_HARDWARE_AUTO /**< Peripheral-controlled tied DE/nRE. */
} thvd1450_direction_t;

/**
 * @brief Application-owned automatic direction extension, retained by reference.
 * @note Active-high peripheral DE drives tied DE/nRE. Only the time callback and
 *     tick_max_hz of clock_port are used; GPIO callbacks may all be NULL.
 *     The UART and clock descriptors, capabilities and hardware settings remain
 *     immutable for the binding lifetime. No concurrent software direction owner.
 */
typedef struct {
    const thvd1450_port_t *clock_port; /**< Stable nominal 1 MHz counter descriptor. */
    const thvd1450_uart_port_t *uart; /**< Existing exclusive UART backend. */
    uint32_t assertion_min_ns; /**< Guaranteed minimum before first start bit, rounded down. */
    uint32_t hold_min_ns; /**< Guaranteed minimum after final stop bit, rounded down. */

    /**
     * @brief Query stable inactive direction independently of TC and buffer quiescence.
     * @param[in,out] context UART backend context.
     * @param[in] operation_id Current generation, or zero during initial setup.
     * @param[out] idle True only if DIR is low and cannot be reasserted by old TX sources.
     * @return OK with valid output, or ERROR with invalid output.
     * @note True evidence remains valid until a new explicit start. A low pin sample,
     *     DMA completion or TC alone is insufficient. Support cancellation before prepare,
     *     after partial start and after normal completion for the supplied generation.
     *     Must be bounded, non-blocking and must not arm a transfer.
     */
    thvd1450_uart_status_t (*query_direction_idle)(
        void *context,
        uint32_t operation_id,
        bool *idle
    );
} thvd1450_auto_de_port_t;

#endif
