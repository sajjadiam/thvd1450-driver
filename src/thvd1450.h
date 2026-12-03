/**
 * @file thvd1450.h
 * @brief Public C11 interface for the THVD1450 half-duplex RS-485 transceiver.
 *
 * @details Non-blocking, caller-owned, scheduler-independent mode control. UART transport is
 *     separate. The core has no heap, internal scheduler, HAL dependency or ISR entry point.
 * @note All APIs run in one serialized owner context. Do not call from an ISR.
 * @note THVD1450_OK denotes acceptance or synchronous success according to the API contract;
 *     asynchronous completion is reported by the state snapshot and event record.
 * @see thvd1450_port.h, thvd1450_config.h
 */
#ifndef THVD1450_H
#define THVD1450_H

#include <stdbool.h>
#include <stdint.h>
#include "thvd1450_config.h"
#include "thvd1450_port.h"

/** @brief Nominal microsecond counter timestamp, modulo 2^32. */
typedef uint32_t thvd1450_time_t;

/** @brief Fixed board wiring, not a software-selectable IC register. */
typedef enum {
    THVD1450_CTRL_TIED = 0, /**< DE and nRE share one DIR GPIO. */
    THVD1450_CTRL_INDEPENDENT, /**< Separate DE and nRE GPIOs. */
    THVD1450_CTRL_DE_ONLY /**< DE controlled; nRE permanently low. */
} thvd1450_control_t;

/** @brief Logical mode (TI SLLSEY3E, section 9.4.1). */
typedef enum {
    THVD1450_MODE_RX = 0, /**< DE=0, nRE=0. */
    THVD1450_MODE_TX, /**< DE=1, nRE=1. */
    THVD1450_MODE_TX_ECHO, /**< DE=1, nRE=0; not full duplex. */
    THVD1450_MODE_STANDBY /**< DE=0, nRE=1. */
} thvd1450_mode_t;

/** @brief Core lifecycle, independent of requested mode. */
typedef enum {
    THVD1450_STATE_UNINITIALIZED = 0, /**< Fresh zero-initialized storage. */
    THVD1450_STATE_TRANSITIONING, /**< Mode sequence or guard pending. */
    THVD1450_STATE_READY, /**< Requested mode and required guards complete. */
    THVD1450_STATE_FAULT /**< Explicit recovery required; no normal mode requests. */
} thvd1450_state_t;

/** @brief Immediate status or asynchronous operation outcome. */
typedef enum {
    THVD1450_OK = 0, /**< Accepted or completed, according to API. */
    THVD1450_ERROR_INVALID_ARG, /**< Invalid pointer, enum, or configuration. */
    THVD1450_ERROR_INVALID_STATE, /**< Operation forbidden in current lifecycle. */
    THVD1450_ERROR_NOT_INITIALIZED, /**< No valid initialized instance. */
    THVD1450_ERROR_UNSUPPORTED, /**< Mode not realizable by wiring profile. */
    THVD1450_ERROR_BUSY, /**< Transition or unread terminal event prevents acceptance. */
    THVD1450_ERROR_PORT, /**< Detectable hardware operation failure. */
    THVD1450_ERROR_NO_DATA /**< No event or deadline available. */
} thvd1450_status_t;

/** @brief Terminal notification for an accepted mode operation. */
typedef enum {
    THVD1450_EVENT_MODE_READY = 0, /**< Requested mode is ready. */
    THVD1450_EVENT_FAULT /**< Mode failed; explicit recovery required. */
} thvd1450_event_type_t;

/** @brief Physical commanded pin levels, not observed electrical bus state. */
typedef struct {
    bool de; /**< Last commanded DE level. */
    bool nre; /**< Last commanded nRE level. */
    bool known; /**< False if any required pin level cannot be established. */
} thvd1450_pins_t;

/** @brief Conservative minimum physical timing guards, in microseconds. */
typedef struct {
    uint32_t tx_enable_us; /**< At least THVD1450_TX_ENABLE_MIN_US. */
    uint32_t rx_enable_us; /**< At least THVD1450_RX_ENABLE_MIN_US. */
    uint32_t disable_us; /**< At least THVD1450_DISABLE_MIN_US. */
} thvd1450_timing_t;

/** @brief Immutable configuration copied into the instance at init. */
typedef struct {
    thvd1450_control_t control; /**< Wiring profile. */
    thvd1450_timing_t timing; /**< Physical minimum delays; not raw tick counts. */
} thvd1450_config_t;

/** @brief Read-only metadata for an exclusive transport binding. */
typedef struct {
    const thvd1450_port_t *port; /**< Exact retained GPIO/time port descriptor. */
    thvd1450_control_t control; /**< Configured wiring profile. */
    bool event_pending; /**< True if a committed core terminal event awaits consumption. */
} thvd1450_binding_info_t;

/** @brief Snapshot separating requested, commanded and ready state. */
typedef struct {
    thvd1450_state_t state; /**< Current lifecycle. */
    thvd1450_mode_t requested_mode; /**< Last accepted requested mode. */
    thvd1450_mode_t ready_mode; /**< Meaningful only when ready_valid is true. */
    thvd1450_pins_t pins; /**< Commanded levels and validity. */
    bool ready_valid; /**< True only after all guards complete. */
    bool release_confirmed; /**< Inactive DE commanded and disable guard elapsed; not readback. */
    thvd1450_status_t last_error; /**< Most recent asynchronous failure or OK. */
} thvd1450_snapshot_t;

/** @brief Retained terminal event, copied out by take_event. */
typedef struct {
    thvd1450_event_type_t type; /**< Terminal category. */
    thvd1450_status_t status; /**< OK for readiness, ERROR_PORT for failure. */
    thvd1450_mode_t mode; /**< Requested mode associated with the operation. */
    thvd1450_time_t timestamp_us; /**< Owner observation time, not physical edge capture. */
    bool release_confirmed; /**< Same commanded release semantics as snapshot. */
} thvd1450_event_t;

/**
 * @brief Caller-owned instance storage; members are private to the implementation.
 * @details Initialize storage with {0} before first init; retain it and port until no use remains.
 *     Do not copy, modify or zero a live instance. The optional transport is its exclusive owner
 *     while bound. No direct application mode request may bypass that ownership.
 */
typedef struct {
    const thvd1450_port_t *port;
    thvd1450_config_t config;
    thvd1450_snapshot_t snapshot;
    thvd1450_event_t event;
    uint32_t tx_enable_ticks;
    uint32_t rx_enable_ticks;
    uint32_t disable_ticks;
    thvd1450_time_t guard_start_us;
    uint32_t guard_ticks;
    uint8_t transition_step; /**< Private normal/abort transition phase. */
    bool guard_active;
    bool event_pending;
} thvd1450_handle_t;

/**
 * @brief API 01: Initializes a fresh instance and starts the RX transition.
 * @param[in,out] handle Zero-initialized caller-owned storage.
 * @param[in] config Configuration copied by value; may be released after return.
 * @param[in] port Immutable descriptor retained by reference.
 * @return OK if accepted, otherwise a validation or port error.
 * @note Validate timing, wiring and mandatory callbacks before GPIO side effects. An accepted
 *     request is not immediately RX-ready. On hardware failure latch FAULT and attempt release. Continue servicing process and consume
 *     the terminal fault event before recovery, even when init returns ERROR_PORT.
 */
thvd1450_status_t thvd1450_init(
    thvd1450_handle_t *handle,
    const thvd1450_config_t *config,
    const thvd1450_port_t *port
);

/**
 * @brief API 02: Accepts a supported non-blocking mode change.
 * @param[in,out] handle Initialized instance.
 * @param[in] mode Requested electrical mode.
 * @return OK if accepted; UNSUPPORTED, BUSY or other error if rejected.
 * @note Same-mode requests when READY are accepted and generate a terminal readiness event without
 *     changing GPIO. Invalid or unsupported requests never change outputs.
 * @warning The owner must establish D idle high before requesting a driver-enabled mode,
 *     and must finish physical UART transmission before requesting release during normal TX.
 */
thvd1450_status_t thvd1450_request_mode(thvd1450_handle_t *handle, thvd1450_mode_t mode);

/**
 * @brief API 03: Copies the current software state.
 * @param[in] handle Instance.
 * @param[out] snapshot Destination for the complete state snapshot.
 * @return OK on success; error for invalid arguments.
 * @note Does not read the bus or measure external pin states.
 */
thvd1450_status_t thvd1450_get_state(
    const thvd1450_handle_t *handle,
    thvd1450_snapshot_t *snapshot
);

/**
 * @brief API 04: Explicitly recovers a faulted instance toward RX.
 * @param[in,out] handle Faulted instance with retained valid configuration.
 * @return OK if accepted, BUSY if a previous terminal event is unread, or an error.
 * @note Also BUSY while a fault-release guard is active. Re-establish safe outputs and wait for guards; never automatically resume TX.
 *     Recovery failure leaves FAULT latched and attempts release.
 */
thvd1450_status_t thvd1450_recover(thvd1450_handle_t *handle);

/**
 * @brief API 05: Consumes one retained terminal event.
 * @param[in,out] handle Initialized instance.
 * @param[out] event Caller-owned destination.
 * @return OK if copied; NO_DATA if no event is pending.
 * @note New mode operations cannot overwrite an unread terminal event.
 */
thvd1450_status_t thvd1450_take_event(thvd1450_handle_t *handle, thvd1450_event_t *event);

/**
 * @brief API 06: Reports immediate owner-context work without waiting.
 * @param[in] handle Initialized instance.
 * @return True when a transition step can execute now or an event awaits consumption.
 * @note May sample the port timebase. Does not advance state or consume events.
 */
bool thvd1450_has_pending(const thvd1450_handle_t *handle);

/**
 * @brief API 07: Copies the next active guard deadline.
 * @param[in] handle Initialized instance.
 * @param[out] deadline_us Absolute modulo-2^32 counter deadline.
 * @return OK if a deadline exists; NO_DATA otherwise.
 * @note The owner may use this scheduling hint, but process always checks elapsed time.
 */
thvd1450_status_t thvd1450_next_deadline(
    const thvd1450_handle_t *handle,
    thvd1450_time_t *deadline_us
);

/**
 * @brief API 09: Supersedes any uncommitted mode transition with an emergency RX request.
 * @param[in,out] handle Initialized instance.
 * @return OK if accepted; BUSY for unread terminal event or pending fault-release guard;
 *     INVALID_STATE for a settled FAULT; ERROR_PORT if immediate release fails.
 * @note Calls force_release in this owner call, then waits for disable and RX guards in
 *     process. Repeated calls during the abort sequence are idempotent and do not restart guards.
 *     The superseded in-flight mode has no separate terminal event. The replacement produces
 *     MODE_READY for RX or FAULT. Previously committed events must first be consumed.
 * @warning May truncate a UART frame. This function is not ISR-safe and does not stop UART/DMA.
 *     After a port failure, service the fault guard/event and use explicit recover.
 */
thvd1450_status_t thvd1450_abort_to_rx(thvd1450_handle_t *handle);

/**
 * @brief API 10: Copies binding metadata without accessing or mutating hardware.
 * @param[in] handle Initialized instance.
 * @param[out] info Destination for port identity, wiring profile and event occupancy.
 * @return OK, INVALID_ARG or NOT_INITIALIZED.
 * @note The caller remains responsible for exclusive ownership. No event is consumed.
 */
thvd1450_status_t thvd1450_get_binding_info(
    const thvd1450_handle_t *handle,
    thvd1450_binding_info_t *info
);

/**
 * @brief API 08: Advances the mode transition by bounded work.
 * @param[in,out] handle Initialized instance.
 * @note Call from the serialized owner periodically or when a deadline expires. No busy waiting.
 *     A guard is satisfied only after the checked elapsed threshold; GPIO timing is measured from
 *     after the physical write. Port errors latch FAULT and attempt immediate release.
 * @warning Do not invoke from ISR or concurrently with any mutating API.
 */
void thvd1450_process(thvd1450_handle_t *handle);

#endif
