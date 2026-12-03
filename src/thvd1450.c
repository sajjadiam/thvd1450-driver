/* Portable THVD1450 mode sequencer; TI SLLSEY3E sections 7.8 and 9.4.1. */
#include "thvd1450.h"
#include <stddef.h>

/* Internal transition phases; normal transitions are derived from pin state. */
enum {
    THVD1450_STEP_NORMAL = 0,
    THVD1450_STEP_ABORT_RELEASE,
    THVD1450_STEP_ABORT_RX
};

/* Convert a physical minimum to ticks, including one tick of phase uncertainty. */
static bool thvd1450_guard_ticks(uint32_t us, uint32_t hz, uint32_t *ticks)
{
    const uint64_t product = (uint64_t)us * hz;
    const uint64_t count = product / UINT64_C(1000000) +
        (product % UINT64_C(1000000) != 0U ? 1U : 0U) + 1U;
    if (count > THVD1450_INTERVAL_MAX_TICKS) {
        return false;
    }
    *ticks = (uint32_t)count;
    return true;
}

/* Select the larger guard when a single GPIO edge affects both paths. */
static uint32_t thvd1450_max_ticks(uint32_t a, uint32_t b)
{
    return a > b ? a : b;
}

/* Read the common monotonic clock only after the port establishes outputs. */
static thvd1450_time_t thvd1450_now(const thvd1450_handle_t *handle)
{
    return handle->port->ops.get_time_us(handle->port->context);
}

/* Arm a guard relative to the completed physical write. */
static void thvd1450_arm(thvd1450_handle_t *handle, uint32_t ticks)
{
    handle->guard_start_us = thvd1450_now(handle);
    handle->guard_ticks = ticks;
    handle->guard_active = true;
}

/* Unsigned subtraction handles rollover; the owner must service within one wrap. */
static bool thvd1450_elapsed(const thvd1450_handle_t *handle)
{
    return (uint32_t)(thvd1450_now(handle) - handle->guard_start_us) >=
        handle->guard_ticks;
}

/* Store one terminal record; admission prevents overwriting an unread event. */
static void thvd1450_publish(thvd1450_handle_t *handle, thvd1450_event_type_t type)
{
    handle->event = (thvd1450_event_t){
        .type = type,
        .status = handle->snapshot.last_error,
        .mode = handle->snapshot.requested_mode,
        .timestamp_us = thvd1450_now(handle),
        .release_confirmed = handle->snapshot.release_confirmed
    };
    handle->event_pending = true;
}

/* Attempt release without relying on possibly stale commanded pin levels. */
static bool thvd1450_begin_release(thvd1450_handle_t *handle)
{
    handle->snapshot.pins.known = false;
    handle->snapshot.release_confirmed = false;
    handle->guard_active = false;
    if (handle->port->ops.force_release(handle->port->context) != THVD1450_PORT_OK) {
        return false;
    }
    handle->snapshot.pins.de = false;
    if (handle->config.control != THVD1450_CTRL_INDEPENDENT) {
        handle->snapshot.pins.nre = false;
        handle->snapshot.pins.known = true;
    }
    thvd1450_arm(handle, handle->disable_ticks);
    return true;
}

/* Latch failure without claiming any unverified bus release. */
static void thvd1450_latch_fault(thvd1450_handle_t *handle)
{
    handle->snapshot.state = THVD1450_STATE_FAULT;
    handle->snapshot.ready_valid = false;
    handle->snapshot.last_error = THVD1450_ERROR_PORT;
    handle->transition_step = THVD1450_STEP_NORMAL;
}

/* Latch port failure and attempt immediate release; publish after its guard. */
static void thvd1450_fault(thvd1450_handle_t *handle)
{
    thvd1450_latch_fault(handle);
    if (!thvd1450_begin_release(handle)) {
        thvd1450_publish(handle, THVD1450_EVENT_FAULT);
    }
}

/* Initialize or recover toward RX without enabling the driver. */
static thvd1450_status_t thvd1450_safe_rx(thvd1450_handle_t *handle)
{
    handle->transition_step = THVD1450_STEP_NORMAL;
    handle->snapshot = (thvd1450_snapshot_t){
        .state = THVD1450_STATE_TRANSITIONING,
        .requested_mode = THVD1450_MODE_RX
    };
    if (handle->port->ops.init_safe(handle->port->context) != THVD1450_PORT_OK) {
        thvd1450_fault(handle);
        return THVD1450_ERROR_PORT;
    }
    handle->snapshot.pins.known = true;
    thvd1450_arm(handle, thvd1450_max_ticks(handle->rx_enable_ticks, handle->disable_ticks));
    return THVD1450_OK;
}

/* Check the wiring profile before any hardware mutation. */
static bool thvd1450_supported(thvd1450_control_t control, thvd1450_mode_t mode)
{
    if (control == THVD1450_CTRL_TIED) {
        return mode == THVD1450_MODE_RX || mode == THVD1450_MODE_TX;
    }
    if (control == THVD1450_CTRL_DE_ONLY) {
        return mode == THVD1450_MODE_RX || mode == THVD1450_MODE_TX_ECHO;
    }
    return control == THVD1450_CTRL_INDEPENDENT;
}

/* Validate an explicit mode without relying on enum ordering or representation. */
static bool thvd1450_valid_mode(thvd1450_mode_t mode)
{
    return mode == THVD1450_MODE_RX || mode == THVD1450_MODE_TX ||
        mode == THVD1450_MODE_TX_ECHO || mode == THVD1450_MODE_STANDBY;
}

/* Check required callbacks and the configured clock upper bound. */
static bool thvd1450_valid_port(thvd1450_control_t control, const thvd1450_port_t *port)
{
    if (port->ops.init_safe == NULL || port->ops.force_release == NULL ||
        port->ops.get_time_us == NULL || port->tick_max_hz < THVD1450_TIMEBASE_NOMINAL_HZ) {
        return false;
    }
    switch (control) {
    case THVD1450_CTRL_TIED:
        return port->ops.set_dir != NULL;
    case THVD1450_CTRL_INDEPENDENT:
        return port->ops.set_de != NULL && port->ops.set_nre != NULL;
    case THVD1450_CTRL_DE_ONLY:
        return port->ops.set_de != NULL;
    default:
        return false;
    }
}

/* Mark a requested mode usable only after all guards have elapsed. */
static void thvd1450_ready(thvd1450_handle_t *handle)
{
    handle->transition_step = THVD1450_STEP_NORMAL;
    handle->snapshot.state = THVD1450_STATE_READY;
    handle->snapshot.ready_mode = handle->snapshot.requested_mode;
    handle->snapshot.ready_valid = true;
    thvd1450_publish(handle, THVD1450_EVENT_MODE_READY);
}

/* =========================================================================
 * API 01: thvd1450_init
 * ========================================================================= */

/* Validate and calculate all guards before committing the instance. */
static bool thvd1450_prepare(thvd1450_handle_t *candidate)
{
    const thvd1450_timing_t *timing = &candidate->config.timing;
    const uint32_t hz = candidate->port->tick_max_hz;
    return timing->tx_enable_us >= THVD1450_TX_ENABLE_MIN_US &&
        timing->rx_enable_us >= THVD1450_RX_ENABLE_MIN_US &&
        timing->disable_us >= THVD1450_DISABLE_MIN_US &&
        thvd1450_guard_ticks(timing->tx_enable_us, hz, &candidate->tx_enable_ticks) &&
        thvd1450_guard_ticks(timing->rx_enable_us, hz, &candidate->rx_enable_ticks) &&
        thvd1450_guard_ticks(timing->disable_us, hz, &candidate->disable_ticks);
}

thvd1450_status_t thvd1450_init(
    thvd1450_handle_t *handle,
    const thvd1450_config_t *config,
    const thvd1450_port_t *port
)
{
    if (handle == NULL || config == NULL || port == NULL) {
        return THVD1450_ERROR_INVALID_ARG;
    }
    if (handle->snapshot.state != THVD1450_STATE_UNINITIALIZED) {
        return THVD1450_ERROR_INVALID_STATE;
    }
    if (!thvd1450_valid_port(config->control, port)) {
        return THVD1450_ERROR_INVALID_ARG;
    }
    thvd1450_handle_t candidate = { .port = port, .config = *config };
    if (!thvd1450_prepare(&candidate)) {
        return THVD1450_ERROR_INVALID_ARG;
    }
    *handle = candidate;
    return thvd1450_safe_rx(handle);
}

/* =========================================================================
 * API 02: thvd1450_request_mode
 * ========================================================================= */
thvd1450_status_t thvd1450_request_mode(thvd1450_handle_t *handle, thvd1450_mode_t mode)
{
    if (handle == NULL || !thvd1450_valid_mode(mode)) {
        return THVD1450_ERROR_INVALID_ARG;
    }
    if (handle->snapshot.state == THVD1450_STATE_UNINITIALIZED) {
        return THVD1450_ERROR_NOT_INITIALIZED;
    }
    if (!thvd1450_supported(handle->config.control, mode)) {
        return THVD1450_ERROR_UNSUPPORTED;
    }
    if (handle->snapshot.state == THVD1450_STATE_FAULT) {
        return THVD1450_ERROR_INVALID_STATE;
    }
    if (handle->snapshot.state != THVD1450_STATE_READY || handle->event_pending) {
        return THVD1450_ERROR_BUSY;
    }
    handle->snapshot.requested_mode = mode;
    if (mode == handle->snapshot.ready_mode) {
        thvd1450_ready(handle);
        return THVD1450_OK;
    }
    handle->snapshot.ready_valid = false;
    handle->snapshot.state = THVD1450_STATE_TRANSITIONING;
    return THVD1450_OK;
}

/* =========================================================================
 * API 03: thvd1450_get_state
 * ========================================================================= */
thvd1450_status_t thvd1450_get_state(
    const thvd1450_handle_t *handle,
    thvd1450_snapshot_t *snapshot
)
{
    if (handle == NULL || snapshot == NULL) {
        return THVD1450_ERROR_INVALID_ARG;
    }
    *snapshot = handle->snapshot;
    return THVD1450_OK;
}

/* =========================================================================
 * API 04: thvd1450_recover
 * ========================================================================= */
thvd1450_status_t thvd1450_recover(thvd1450_handle_t *handle)
{
    if (handle == NULL) {
        return THVD1450_ERROR_INVALID_ARG;
    }
    if (handle->snapshot.state == THVD1450_STATE_UNINITIALIZED) {
        return THVD1450_ERROR_NOT_INITIALIZED;
    }
    if (handle->snapshot.state != THVD1450_STATE_FAULT) {
        return THVD1450_ERROR_INVALID_STATE;
    }
    if (handle->event_pending || handle->guard_active) {
        return THVD1450_ERROR_BUSY;
    }
    return thvd1450_safe_rx(handle);
}

/* =========================================================================
 * API 05: thvd1450_take_event
 * ========================================================================= */
thvd1450_status_t thvd1450_take_event(thvd1450_handle_t *handle, thvd1450_event_t *event)
{
    if (handle == NULL || event == NULL) {
        return THVD1450_ERROR_INVALID_ARG;
    }
    if (handle->snapshot.state == THVD1450_STATE_UNINITIALIZED) {
        return THVD1450_ERROR_NOT_INITIALIZED;
    }
    if (!handle->event_pending) {
        return THVD1450_ERROR_NO_DATA;
    }
    *event = handle->event;
    handle->event_pending = false;
    return THVD1450_OK;
}

/* =========================================================================
 * API 06: thvd1450_has_pending
 * ========================================================================= */
bool thvd1450_has_pending(const thvd1450_handle_t *handle)
{
    if (handle == NULL || handle->snapshot.state == THVD1450_STATE_UNINITIALIZED) {
        return false;
    }
    if (handle->event_pending) {
        return true;
    }
    if (handle->guard_active) {
        return thvd1450_elapsed(handle);
    }
    return handle->snapshot.state == THVD1450_STATE_TRANSITIONING;
}

/* =========================================================================
 * API 07: thvd1450_next_deadline
 * ========================================================================= */
thvd1450_status_t thvd1450_next_deadline(
    const thvd1450_handle_t *handle,
    thvd1450_time_t *deadline_us
)
{
    if (handle == NULL || deadline_us == NULL) {
        return THVD1450_ERROR_INVALID_ARG;
    }
    if (handle->snapshot.state == THVD1450_STATE_UNINITIALIZED) {
        return THVD1450_ERROR_NOT_INITIALIZED;
    }
    if (!handle->guard_active) {
        return THVD1450_ERROR_NO_DATA;
    }
    *deadline_us = (uint32_t)(handle->guard_start_us + handle->guard_ticks);
    return THVD1450_OK;
}

/* =========================================================================
 * API 09: thvd1450_abort_to_rx
 * ========================================================================= */
thvd1450_status_t thvd1450_abort_to_rx(thvd1450_handle_t *handle)
{
    if (handle == NULL) {
        return THVD1450_ERROR_INVALID_ARG;
    }
    if (handle->snapshot.state == THVD1450_STATE_UNINITIALIZED) {
        return THVD1450_ERROR_NOT_INITIALIZED;
    }
    if (handle->event_pending ||
        (handle->snapshot.state == THVD1450_STATE_FAULT && handle->guard_active)) {
        return THVD1450_ERROR_BUSY;
    }
    if (handle->snapshot.state == THVD1450_STATE_FAULT) {
        return THVD1450_ERROR_INVALID_STATE;
    }
    if (handle->transition_step != THVD1450_STEP_NORMAL) {
        return THVD1450_OK;
    }
    handle->snapshot.state = THVD1450_STATE_TRANSITIONING;
    handle->snapshot.requested_mode = THVD1450_MODE_RX;
    handle->snapshot.ready_valid = false;
    handle->snapshot.last_error = THVD1450_OK;
    handle->transition_step = THVD1450_STEP_ABORT_RELEASE;
    if (!thvd1450_begin_release(handle)) {
        thvd1450_latch_fault(handle);
        thvd1450_publish(handle, THVD1450_EVENT_FAULT);
        return THVD1450_ERROR_PORT;
    }
    return THVD1450_OK;
}

/* =========================================================================
 * API 10: thvd1450_get_binding_info
 * ========================================================================= */
thvd1450_status_t thvd1450_get_binding_info(
    const thvd1450_handle_t *handle,
    thvd1450_binding_info_t *info
)
{
    if (handle == NULL || info == NULL) {
        return THVD1450_ERROR_INVALID_ARG;
    }
    if (handle->snapshot.state == THVD1450_STATE_UNINITIALIZED) {
        return THVD1450_ERROR_NOT_INITIALIZED;
    }
    *info = (thvd1450_binding_info_t){
        .port = handle->port,
        .control = handle->config.control,
        .event_pending = handle->event_pending
    };
    return THVD1450_OK;
}

/* =========================================================================
 * API 08: thvd1450_process
 * ========================================================================= */

/* Change a shared direction pin exactly once; wait for both affected paths. */
static void thvd1450_apply_dir(thvd1450_handle_t *handle, bool high)
{
    if (handle->port->ops.set_dir(handle->port->context, high) != THVD1450_PORT_OK) {
        thvd1450_fault(handle);
        return;
    }
    handle->snapshot.pins.de = high;
    handle->snapshot.pins.nre = high;
    handle->snapshot.release_confirmed = false;
    const uint32_t enable = high ? handle->tx_enable_ticks : handle->rx_enable_ticks;
    thvd1450_arm(handle, thvd1450_max_ticks(enable, handle->disable_ticks));
}

/* Change DE without altering receiver state. */
static void thvd1450_apply_de(thvd1450_handle_t *handle, bool high)
{
    if (handle->port->ops.set_de(handle->port->context, high) != THVD1450_PORT_OK) {
        thvd1450_fault(handle);
        return;
    }
    handle->snapshot.pins.de = high;
    handle->snapshot.release_confirmed = false;
    thvd1450_arm(handle, high ? handle->tx_enable_ticks : handle->disable_ticks);
}

/* Change nRE without altering driver state. */
static void thvd1450_apply_nre(thvd1450_handle_t *handle, bool high)
{
    if (handle->port->ops.set_nre(handle->port->context, high) != THVD1450_PORT_OK) {
        thvd1450_fault(handle);
        return;
    }
    handle->snapshot.pins.nre = high;
    thvd1450_arm(handle, high ? handle->disable_ticks : handle->rx_enable_ticks);
}

/* Enable the receiver first when requested; disable it only after DE is settled. */
static void thvd1450_advance(thvd1450_handle_t *handle)
{
    const thvd1450_mode_t mode = handle->snapshot.requested_mode;
    const bool de = mode == THVD1450_MODE_TX || mode == THVD1450_MODE_TX_ECHO;
    const bool nre = mode == THVD1450_MODE_TX || mode == THVD1450_MODE_STANDBY;
    const thvd1450_pins_t pins = handle->snapshot.pins;
    if (handle->config.control == THVD1450_CTRL_TIED && pins.de != de) {
        thvd1450_apply_dir(handle, de);
    } else if (pins.nre && !nre) {
        thvd1450_apply_nre(handle, false);
    } else if (pins.de != de) {
        thvd1450_apply_de(handle, de);
    } else if (pins.nre != nre) {
        thvd1450_apply_nre(handle, nre);
    } else {
        thvd1450_ready(handle);
    }
}

void thvd1450_process(thvd1450_handle_t *handle)
{
    if (handle == NULL || handle->snapshot.state == THVD1450_STATE_UNINITIALIZED) {
        return;
    }
    if (handle->guard_active) {
        if (!thvd1450_elapsed(handle)) {
            return;
        }
        handle->guard_active = false;
        if (!handle->snapshot.pins.de) {
            handle->snapshot.release_confirmed = true;
        }
        if (handle->snapshot.state == THVD1450_STATE_FAULT) {
            thvd1450_publish(handle, THVD1450_EVENT_FAULT);
            return;
        }
        if (handle->transition_step == THVD1450_STEP_ABORT_RELEASE) {
            /* DE is already inactive; restore RX without re-entering the cancelled path. */
            if (thvd1450_safe_rx(handle) == THVD1450_OK) {
                handle->transition_step = THVD1450_STEP_ABORT_RX;
                handle->snapshot.release_confirmed = true;
            }
            return;
        }
    }
    if (handle->snapshot.state == THVD1450_STATE_TRANSITIONING) {
        thvd1450_advance(handle);
    }
}
