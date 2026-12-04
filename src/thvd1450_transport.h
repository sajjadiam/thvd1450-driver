/**
 * @file thvd1450_transport.h
 * @brief Optional non-blocking byte transport with software or automatic direction.
 *
 * @details Portable owner-context transaction sequencer.
 *     One serialized owner, one TX transaction, no heap, no internal queue or protocol stack.
 * @note Every API is owner-context only. The backend ISR publishes hardware events through
 *     its own mailbox; no application callback is invoked from ISR.
 * @see thvd1450_port.h, thvd1450.h
 */
#ifndef THVD1450_TRANSPORT_H
#define THVD1450_TRANSPORT_H

#include <stdbool.h>
#include <stddef.h>
#include <stdint.h>
#include "thvd1450.h"
#include "thvd1450_port.h"

/** @brief Synchronous API outcome; accepted operations complete asynchronously. */
typedef enum {
    THVD1450_TRANSPORT_OK = 0, /**< Accepted or synchronous success. */
    THVD1450_TRANSPORT_ERROR_INVALID_ARG, /**< Invalid argument or configuration. */
    THVD1450_TRANSPORT_ERROR_INVALID_STATE, /**< Operation not allowed in current state. */
    THVD1450_TRANSPORT_ERROR_NOT_INITIALIZED, /**< No initialized binding. */
    THVD1450_TRANSPORT_ERROR_UNSUPPORTED, /**< Wiring/backend lacks requested capability. */
    THVD1450_TRANSPORT_ERROR_BUSY, /**< Operation or unread terminal event prevents acceptance. */
    THVD1450_TRANSPORT_ERROR_NO_DATA, /**< No event or deadline available. */
    THVD1450_TRANSPORT_ERROR_PORT /**< Detectable backend/core operation failure. */
} thvd1450_transport_status_t;

/** @brief Transport lifecycle. */
typedef enum {
    THVD1450_TRANSPORT_STATE_UNINITIALIZED = 0, /**< Zero-initialized storage. */
    THVD1450_TRANSPORT_STATE_INITIALIZING, /**< Establishing initial remote RX window. */
    THVD1450_TRANSPORT_STATE_RX_IDLE, /**< Ready to accept a transaction. */
    THVD1450_TRANSPORT_STATE_TX_PREPARE, /**< Suppress RX and prepare UART. */
    THVD1450_TRANSPORT_STATE_TX_ENABLE_WAIT, /**< Await core TX readiness. */
    THVD1450_TRANSPORT_STATE_TX_ACTIVE, /**< Start/feed/drain UART. */
    THVD1450_TRANSPORT_STATE_TX_HOLD_WAIT, /**< Final TC observed; hold guard pending. */
    THVD1450_TRANSPORT_STATE_RX_RECOVERY, /**< Return to RX and open acceptance window. */
    THVD1450_TRANSPORT_STATE_ABORTING, /**< Release bus and quiesce hardware. */
    THVD1450_TRANSPORT_STATE_FAULT, /**< Explicit recovery required. */
    THVD1450_TRANSPORT_STATE_RECOVERING /**< Bounded explicit recovery in progress. */
} thvd1450_transport_state_t;

/** @brief Result of an asynchronous operation, not request acceptance. */
typedef enum {
    THVD1450_TRANSPORT_RESULT_NONE = 0, /**< No completed operation. */
    THVD1450_TRANSPORT_RESULT_SUCCESS, /**< Requested local operation completed. */
    THVD1450_TRANSPORT_RESULT_ABORTED, /**< User cancelled; frame may be truncated. */
    THVD1450_TRANSPORT_RESULT_TIMEOUT, /**< Transaction deadline reached. */
    THVD1450_TRANSPORT_RESULT_ERROR /**< Backend/core or cleanup failure. */
} thvd1450_transport_result_t;

/** @brief Application event category. */
typedef enum {
    THVD1450_TRANSPORT_EVENT_RX_READY = 0, /**< Initial RX setup completed. */
    THVD1450_TRANSPORT_EVENT_TX_RESULT, /**< Exactly one terminal result per accepted TX. */
    THVD1450_TRANSPORT_EVENT_RECOVERY_RESULT, /**< Explicit recovery ended. */
    THVD1450_TRANSPORT_EVENT_FAULT, /**< Initial/idle failure outside a TX or recovery. */
    THVD1450_TRANSPORT_EVENT_RX_ACTIVITY /**< Coalesced RX notifications; see rx_flags. */
} thvd1450_transport_event_type_t;

/** @brief Per-instance policy copied during initialization. */
typedef struct {
    thvd1450_mode_t tx_mode; /**< TX for tied/independent; TX_ECHO for independent/DE-only. */
    uint32_t tx_hold_us; /**< Physical minimum >= THVD1450_TX_HOLD_MIN_US. */
    uint32_t cleanup_timeout_ticks; /**< Nominal counter ticks, 1..INTERVAL_MAX_TICKS. */
} thvd1450_transport_config_t;

/** @brief Physical timing policy for peripheral-owned automatic direction. */
typedef struct {
    thvd1450_control_t control; /**< Only THVD1450_CTRL_TIED is supported. */
    thvd1450_timing_t timing; /**< Physical minimum TX/RX/disable guards in us. */
    uint32_t tx_hold_us; /**< Minimum peripheral hold in us. */
    uint32_t cleanup_timeout_ticks; /**< Nominal ticks, 1..INTERVAL_MAX_TICKS. */
} thvd1450_auto_de_config_t;

/** @brief Caller-owned request descriptor, copied upon acceptance. */
typedef struct {
    const uint8_t *data; /**< Immutable TX bytes until buffer release is confirmed. */
    size_t length; /**< Nonzero; no greater than backend maximum. */
    uint32_t timeout_ticks; /**< Overall timeout in nominal 1 us ticks, 1..INTERVAL_MAX_TICKS. */
} thvd1450_transport_tx_request_t;

/** @brief Exclusive binding; descriptors must outlive the transport. */
typedef struct {
    thvd1450_handle_t *core; /**< Initialized core, RX-ready and all core events consumed. */
    const thvd1450_port_t *clock_port; /**< Optional; NULL derives it from core, otherwise must match exactly. */
    const thvd1450_uart_port_t *uart; /**< Initialized UART backend; exclusive resource use. */
} thvd1450_transport_binding_t;

/** @brief Observable transport state; no direct access to hardware registers. */
typedef struct {
    thvd1450_transport_state_t state; /**< Current lifecycle. */
    thvd1450_transport_result_t last_result; /**< Last committed terminal result. */
    uint32_t operation_id; /**< Current or last TX generation; zero before first TX. */
    bool tx_buffer_owned; /**< True until the backend cannot access the TX buffer. */
    bool bus_release_confirmed; /**< Direction evidence plus disable guard; not bus measurement. */
    bool rx_ready; /**< RX guard complete and backend remote acceptance established. */
    bool cleanup_failed; /**< Recovery required; inspect buffer and bus evidence. */
} thvd1450_transport_snapshot_t;

/**
 * @brief Copied application event.
 * @note For TX_RESULT, result is the primary outcome; cleanup_failed is independent.
 *     buffer_released is positive evidence only for operation_id. If false, retain the buffer
 *     until a later RECOVERY_RESULT confirms release for the same ID. RX_ACTIVITY never
 *     releases a TX buffer and carries no operation ID.
 */
typedef struct {
    thvd1450_transport_event_type_t type; /**< Event category. */
    thvd1450_transport_result_t result; /**< Primary operation result, or NONE for RX activity. */
    uint32_t operation_id; /**< Associated TX generation, or zero. */
    thvd1450_time_t timestamp_us; /**< Owner commit time in nominal counter ticks. */
    uint32_t rx_flags; /**< THVD1450_UART_RX_* flags for RX_ACTIVITY only. */
    bool buffer_released; /**< Positive quiescence evidence for associated TX. */
    bool bus_release_confirmed; /**< Commanded-release evidence; not external measurement. */
    bool rx_ready; /**< Remote acceptance window open. */
    bool cleanup_failed; /**< Cleanup incomplete or failed; no new TX allowed. */
} thvd1450_transport_event_t;

/**
 * @brief Caller-owned instance storage; members are private to the implementation.
 * @details Initialize with {0}. Do not copy, mutate or reset a live instance. The owner must
 *     retain the binding, backend context and any outstanding TX storage.
 * @note Layout is provisional until the implementation review; no stable binary ABI yet.
 */
typedef struct {
    thvd1450_transport_binding_t binding;
    thvd1450_transport_config_t config;
    thvd1450_transport_snapshot_t snapshot;
    thvd1450_transport_event_t terminal_event;
    thvd1450_uart_tx_t tx;
    thvd1450_time_t transaction_start_us;
    thvd1450_time_t cleanup_start_us;
    thvd1450_time_t hold_start_us;
    uint32_t transaction_timeout_ticks;
    uint32_t hold_ticks;
    uint32_t rx_flags;
    thvd1450_transport_result_t pending_result;
    uint8_t phase;
    bool terminal_pending;
    bool abort_requested;
    bool core_cancel_started;
    bool core_recover_attempted;
    bool uart_abort_done;
    bool cleanup_quiescent;
    bool cleanup_suppressed;
    thvd1450_direction_t direction;
    const thvd1450_auto_de_port_t *auto_de;
    thvd1450_time_t auto_idle_start_us;
    uint32_t auto_rx_ticks;
    uint32_t auto_disable_ticks;
    bool auto_idle_seen;
    bool auto_rx_guard_done;
} thvd1450_transport_handle_t;

/**
 * @brief API 01: Bind an RX-ready core and configured UART; start remote RX setup.
 * @param[in,out] handle Fresh zero-initialized storage.
 * @param[in] config Policy copied by value.
 * @param[in] binding Binding copied by value; referenced resources retained.
 * @return OK if accepted, otherwise a validation error.
 * @pre Core is RX-ready, has no unread event and is exclusively available to this transport.
 * @note A NULL clock_port is resolved from the bound core; a non-NULL mismatch is rejected.
 *     No new TX until initialization completion is consumed. Initial setup uses cleanup budget.
 */
thvd1450_transport_status_t thvd1450_transport_init(
    thvd1450_transport_handle_t *handle,
    const thvd1450_transport_config_t *config,
    const thvd1450_transport_binding_t *binding
);

/**
 * @brief API 02: Accept one asynchronous TX request without copying payload bytes.
 * @param[in,out] handle Initialized transport.
 * @param[in] request Borrowed request descriptor; its data must remain valid.
 * @return OK if accepted, BUSY if active or an unread terminal event exists, or another error.
 * @warning A rejected request never transfers ownership. Accepted data must stay immutable
 *     until an event confirms buffer_released for its operation ID, even on timeout or fault.
 */
thvd1450_transport_status_t thvd1450_transport_send(
    thvd1450_transport_handle_t *handle,
    const thvd1450_transport_tx_request_t *request
);

/**
 * @brief API 03: Request cancellation of an accepted transaction.
 * @param[in,out] handle Initialized transport with active TX.
 * @return OK if cancellation accepted; INVALID_STATE if no cancellable transaction exists.
 * @note Idempotent during ABORTING. The next process invocation prioritizes immediate core
 *     release (software) or peripheral abort/release (automatic) before normal TX work. No success is published after acceptance.
 * @warning Cancellation can truncate a frame. This owner API is not an asynchronous safety ISR.
 */
thvd1450_transport_status_t thvd1450_transport_abort(thvd1450_transport_handle_t *handle);

/**
 * @brief API 04: Explicitly attempt recovery of a faulted transport toward RX.
 * @param[in,out] handle Faulted transport with prior terminal event consumed.
 * @return OK if accepted; BUSY for unread terminal event; otherwise an error.
 * @note A new bounded cleanup interval applies. Do not retry TX automatically. The recovery
 *     event repeats outstanding generation and buffer-release evidence, even on failure.
 */
thvd1450_transport_status_t thvd1450_transport_recover(thvd1450_transport_handle_t *handle);

/**
 * @brief API 05: Copy the current software state.
 * @param[in] handle Instance.
 * @param[out] snapshot Destination.
 * @return OK or argument/state error.
 * @note Snapshot is diagnostic; buffer reuse requires consumption of the matching event.
 */
thvd1450_transport_status_t thvd1450_transport_get_state(
    const thvd1450_transport_handle_t *handle,
    thvd1450_transport_snapshot_t *snapshot
);

/**
 * @brief API 06: Consume a retained terminal event or coalesced RX activity.
 * @param[in,out] handle Initialized transport.
 * @param[out] event Destination.
 * @return OK, NO_DATA or error.
 * @note Terminal events take precedence. RX activity cannot overwrite them. Consume the
 *     terminal event before another TX or recovery is admitted.
 */
thvd1450_transport_status_t thvd1450_transport_take_event(
    thvd1450_transport_handle_t *handle,
    thvd1450_transport_event_t *event
);

/**
 * @brief API 07: Read available remote bytes from the optional backend RX ring.
 * @param[in,out] handle Initialized transport.
 * @param[out] data Destination, distinct from ring and outstanding TX storage.
 * @param[in] capacity Nonzero byte bound, no greater than max_rx_read.
 * @param[out] count Bytes copied, zero when empty.
 * @return OK, UNSUPPORTED if no ring reader, or error.
 * @note Reading already accepted bytes is allowed during TX; no new local echo is delivered.
 */
thvd1450_transport_status_t thvd1450_transport_read(
    thvd1450_transport_handle_t *handle,
    uint8_t *data,
    size_t capacity,
    size_t *count
);

/**
 * @brief API 08: Report eligible owner work, pending events or backend notifications.
 * @param[in] handle Initialized transport.
 * @return True if servicing may make progress.
 * @note May sample backend/clock without consuming events. A pending backend step may require
 *     bounded retries; this hint is not a guarantee of progress and is not a busy-loop request.
 *     If the UART has_events callback is NULL, returns true in non-fault initialized states;
 *     use periodic owner service, not an unbounded while(has_pending) loop.
 */
bool thvd1450_transport_has_pending(const thvd1450_transport_handle_t *handle);

/**
 * @brief API 09: Return earliest active transaction, cleanup, hold or core guard deadline.
 * @param[in] handle Initialized transport.
 * @param[out] deadline_us Absolute modulo-2^32 nominal counter deadline.
 * @return OK, NO_DATA or error.
 * @note Return current time if a deadline is already due. Owner still must service hardware
 *     notifications and fallback retries; no internal timer or scheduler is allocated.
 */
thvd1450_transport_status_t thvd1450_transport_next_deadline(
    const thvd1450_transport_handle_t *handle,
    thvd1450_time_t *deadline_us
);

/**
 * @brief API 11: Initialize the tied peripheral-owned automatic direction path.
 * @param[in,out] handle Fresh zero-initialized storage.
 * @param[in] config Physical timing policy copied by value.
 * @param[in] port Immutable application descriptor retained by reference.
 * @return OK if accepted, UNSUPPORTED for wiring/timing capability, or validation error.
 * @pre Application configured active-high automatic DE, stable clock and UART; no other
 *     direction owner or outstanding TX. RX delivery initially suppressed by application.
 * @note No GPIO core is bound. Initialization waits for stable idle and RX/disable guards,
 *     then publishes RX_READY. Do not send until that event is consumed.
 * @warning Timing capability is an application guarantee, not measured by this API.
 */
thvd1450_transport_status_t thvd1450_transport_init_auto_de(
    thvd1450_transport_handle_t *handle,
    const thvd1450_auto_de_config_t *config,
    const thvd1450_auto_de_port_t *port
);

/**
 * @brief API 10: Execute bounded transport work and service the bound direction path.
 * @param[in,out] handle Initialized transport.
 * @note Check abort/error/timeout before normal progress; final TC and confirmed buffer
 *     quiescence are independent completion conditions. Open RX only after direction/RX guards.
 * @warning Call periodically or on external events/deadlines; no IRQ or concurrent calls.
 */
void thvd1450_transport_process(thvd1450_transport_handle_t *handle);

#endif
