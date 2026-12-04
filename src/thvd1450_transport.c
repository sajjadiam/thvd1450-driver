/* Optional portable UART transaction sequencer. No peripheral or scheduler dependency. */
#include "thvd1450_transport.h"

/* Phase values are local to the associated transport state. */
enum {
    THVD1450_TRANSPORT_PHASE_FIRST = 0,
    THVD1450_TRANSPORT_PHASE_SECOND,
    THVD1450_TRANSPORT_PHASE_THIRD,
    THVD1450_TRANSPORT_PHASE_FOURTH
};

/* Software binds the core clock; automatic direction binds the application clock. */
static thvd1450_time_t thvd1450_transport_now(const thvd1450_transport_handle_t *h)
{
    const thvd1450_port_t *p = h->binding.clock_port;
    return p->ops.get_time_us(p->context);
}

/* Use modulo subtraction and the documented bounded service interval. */
static uint32_t thvd1450_transport_remaining(uint32_t now, uint32_t start, uint32_t ticks)
{
    const uint32_t elapsed = (uint32_t)(now - start);
    return elapsed >= ticks ? 0U : ticks - elapsed;
}

/* Classify only states that own an uncommitted normal TX operation. */
static bool thvd1450_transport_active(thvd1450_transport_state_t state)
{
    return state == THVD1450_TRANSPORT_STATE_TX_PREPARE ||
        state == THVD1450_TRANSPORT_STATE_TX_ENABLE_WAIT ||
        state == THVD1450_TRANSPORT_STATE_TX_ACTIVE ||
        state == THVD1450_TRANSPORT_STATE_TX_HOLD_WAIT ||
        state == THVD1450_TRANSPORT_STATE_RX_RECOVERY;
}

/* Cleanup also includes the separately budgeted initial RX setup. */
static bool thvd1450_transport_cleanup_state(thvd1450_transport_state_t state)
{
    return state == THVD1450_TRANSPORT_STATE_INITIALIZING ||
        state == THVD1450_TRANSPORT_STATE_ABORTING ||
        state == THVD1450_TRANSPORT_STATE_RECOVERING;
}

/* Compare the overall transaction budget independently of the current guard. */
static bool thvd1450_transport_tx_expired(const thvd1450_transport_handle_t *h)
{
    return thvd1450_transport_remaining(thvd1450_transport_now(h), h->transaction_start_us,
        h->transaction_timeout_ticks) == 0U;
}

/* Cleanup is bounded even when the UART cannot retire a DMA transfer. */
static bool thvd1450_transport_cleanup_expired(const thvd1450_transport_handle_t *h)
{
    return thvd1450_transport_remaining(thvd1450_transport_now(h), h->cleanup_start_us,
        h->config.cleanup_timeout_ticks) == 0U;
}

/* Hold starts at observation of final TC, never at DMA feed completion. */
static bool thvd1450_transport_hold_elapsed(const thvd1450_transport_handle_t *h)
{
    return thvd1450_transport_remaining(thvd1450_transport_now(h), h->hold_start_us,
        h->hold_ticks) == 0U;
}

/* State changes reset the local phase; the next owner call advances the new state. */
static void thvd1450_transport_enter(
    thvd1450_transport_handle_t *h,
    thvd1450_transport_state_t state
)
{
    h->snapshot.state = state;
    h->phase = THVD1450_TRANSPORT_PHASE_FIRST;
}

/* Obtain commanded bus evidence without accessing private core storage. */
static thvd1450_snapshot_t thvd1450_transport_core_state(thvd1450_transport_handle_t *h)
{
    thvd1450_snapshot_t s = {0};
    (void)thvd1450_get_state(h->binding.core, &s);
    h->snapshot.bus_release_confirmed = s.release_confirmed;
    return s;
}

/* Exclusive binding permits consumption of the core's single terminal slot. */
static void thvd1450_transport_drain_core(thvd1450_transport_handle_t *h)
{
    thvd1450_event_t event;
    (void)thvd1450_take_event(h->binding.core, &event);
}

/* Copy a terminal record once; RX flags have a separate coalesced mailbox. */
static void thvd1450_transport_publish(
    thvd1450_transport_handle_t *h,
    thvd1450_transport_event_type_t type,
    thvd1450_transport_result_t result
)
{
    const bool associated = type == THVD1450_TRANSPORT_EVENT_TX_RESULT ||
        type == THVD1450_TRANSPORT_EVENT_RECOVERY_RESULT;
    const uint32_t id = associated ? h->snapshot.operation_id : 0U;
    h->snapshot.last_result = result;
    h->terminal_event = (thvd1450_transport_event_t){
        .type = type, .result = result, .operation_id = id,
        .timestamp_us = thvd1450_transport_now(h),
        .buffer_released = id != 0U && !h->snapshot.tx_buffer_owned,
        .bus_release_confirmed = h->snapshot.bus_release_confirmed,
        .rx_ready = h->snapshot.rx_ready, .cleanup_failed = h->snapshot.cleanup_failed
    };
    h->terminal_pending = true;
}

/* Identify the explicitly initialized direction owner. */
static bool thvd1450_transport_auto(const thvd1450_transport_handle_t *h)
{
    return h->direction == THVD1450_DIRECTION_HARDWARE_AUTO;
}

/* Invalidate evidence before a new transaction or emergency release episode. */
static void thvd1450_transport_auto_reset(thvd1450_transport_handle_t *h)
{
    h->auto_idle_seen = false;
    h->auto_rx_guard_done = false;
    h->snapshot.bus_release_confirmed = false;
}

/* Reset cleanup progress, not the transaction's primary failure or generation. */
static void thvd1450_transport_reset_cleanup(thvd1450_transport_handle_t *h)
{
    h->cleanup_start_us = thvd1450_transport_now(h);
    h->snapshot.rx_ready = false;
    h->snapshot.cleanup_failed = false;
    h->core_cancel_started = false;
    h->core_recover_attempted = false;
    h->uart_abort_done = false;
    h->cleanup_quiescent = false;
    h->cleanup_suppressed = false;
    if (thvd1450_transport_auto(h)) {
        thvd1450_transport_auto_reset(h);
    }
}

/* =========================================================================
 * API 01: thvd1450_transport_init
 * ========================================================================= */

/* Reject incomplete backends before claiming the binding. */
static bool thvd1450_transport_valid_uart(const thvd1450_uart_port_t *p)
{
    return p->max_tx_length != 0U && p->ops.prepare_tx != NULL &&
        p->ops.start_tx != NULL && p->ops.take_events != NULL &&
        p->ops.request_abort != NULL &&
        p->ops.query_quiescent != NULL && p->ops.configure_rx != NULL &&
        ((p->ops.read_rx == NULL) == (p->max_rx_read == 0U)) &&
        (p->backend == THVD1450_UART_INTERRUPT || p->backend == THVD1450_UART_DMA ||
        p->backend == THVD1450_UART_POLLING);
}

/* Check the configured TX mode against the physical wiring. */
static bool thvd1450_transport_mode_supported(thvd1450_control_t c, thvd1450_mode_t mode)
{
    if (mode == THVD1450_MODE_TX) {
        return c == THVD1450_CTRL_TIED || c == THVD1450_CTRL_INDEPENDENT;
    }
    return mode == THVD1450_MODE_TX_ECHO &&
        (c == THVD1450_CTRL_INDEPENDENT || c == THVD1450_CTRL_DE_ONLY);
}

/* Convert a physical guard with an upper clock bound and one phase tick. */
static bool thvd1450_transport_guard_ticks(uint32_t us, uint32_t hz, uint32_t *ticks)
{
    const uint64_t product = (uint64_t)us * hz;
    const uint64_t n = product / UINT64_C(1000000) +
        (product % UINT64_C(1000000) != 0U ? 1U : 0U) + 1U;
    if (n > THVD1450_INTERVAL_MAX_TICKS) {
        return false;
    }
    *ticks = (uint32_t)n;
    return true;
}

/* Validate the core binding and configuration using only public core queries. */
static thvd1450_transport_status_t thvd1450_transport_validate(
    const thvd1450_transport_config_t *c,
    const thvd1450_transport_binding_t *b,
    uint32_t *hold_ticks,
    const thvd1450_port_t **clock_port
)
{
    thvd1450_binding_info_t info;
    thvd1450_snapshot_t s;
    if (b->core == NULL || b->uart == NULL ||
        !thvd1450_transport_valid_uart(b->uart) || c->cleanup_timeout_ticks == 0U ||
        c->cleanup_timeout_ticks > THVD1450_INTERVAL_MAX_TICKS) {
        return THVD1450_TRANSPORT_ERROR_INVALID_ARG;
    }
    if (thvd1450_get_binding_info(b->core, &info) != THVD1450_OK ||
        thvd1450_get_state(b->core, &s) != THVD1450_OK ||
        s.state != THVD1450_STATE_READY || !s.ready_valid || !s.release_confirmed ||
        s.ready_mode != THVD1450_MODE_RX || info.event_pending) {
        return THVD1450_TRANSPORT_ERROR_INVALID_STATE;
    }
    if ((b->clock_port != NULL && info.port != b->clock_port) ||
        c->tx_hold_us < THVD1450_TX_HOLD_MIN_US ||
        !thvd1450_transport_guard_ticks(c->tx_hold_us, info.port->tick_max_hz, hold_ticks)) {
        return THVD1450_TRANSPORT_ERROR_INVALID_ARG;
    }
    if (c->tx_mode != THVD1450_MODE_TX && c->tx_mode != THVD1450_MODE_TX_ECHO) {
        return THVD1450_TRANSPORT_ERROR_INVALID_ARG;
    }
    *clock_port = info.port;
    return thvd1450_transport_mode_supported(info.control, c->tx_mode) ?
        THVD1450_TRANSPORT_OK : THVD1450_TRANSPORT_ERROR_UNSUPPORTED;
}

thvd1450_transport_status_t thvd1450_transport_init(
    thvd1450_transport_handle_t *handle,
    const thvd1450_transport_config_t *config,
    const thvd1450_transport_binding_t *binding
)
{
    if (handle == NULL || config == NULL || binding == NULL) {
        return THVD1450_TRANSPORT_ERROR_INVALID_ARG;
    }
    if (handle->snapshot.state != THVD1450_TRANSPORT_STATE_UNINITIALIZED) {
        return THVD1450_TRANSPORT_ERROR_INVALID_STATE;
    }
    uint32_t hold;
    const thvd1450_port_t *clock_port;
    const thvd1450_transport_status_t status = thvd1450_transport_validate(
        config, binding, &hold, &clock_port
    );
    if (status != THVD1450_TRANSPORT_OK) {
        return status;
    }
    *handle = (thvd1450_transport_handle_t){
        .binding = *binding, .config = *config, .hold_ticks = hold
    };
    handle->binding.clock_port = clock_port;
    handle->snapshot.bus_release_confirmed = true;
    thvd1450_transport_enter(handle, THVD1450_TRANSPORT_STATE_INITIALIZING);
    handle->cleanup_start_us = thvd1450_transport_now(handle);
    return THVD1450_TRANSPORT_OK;
}

/* =========================================================================
 * API 02: thvd1450_transport_send
 * ========================================================================= */
thvd1450_transport_status_t thvd1450_transport_send(
    thvd1450_transport_handle_t *handle,
    const thvd1450_transport_tx_request_t *request
)
{
    if (handle == NULL || request == NULL || request->data == NULL || request->length == 0U ||
        request->timeout_ticks == 0U || request->timeout_ticks > THVD1450_INTERVAL_MAX_TICKS) {
        return THVD1450_TRANSPORT_ERROR_INVALID_ARG;
    }
    if (handle->snapshot.state == THVD1450_TRANSPORT_STATE_UNINITIALIZED) {
        return THVD1450_TRANSPORT_ERROR_NOT_INITIALIZED;
    }
    if (request->length > handle->binding.uart->max_tx_length) {
        return THVD1450_TRANSPORT_ERROR_INVALID_ARG;
    }
    if (handle->terminal_pending || thvd1450_transport_active(handle->snapshot.state) ||
        thvd1450_transport_cleanup_state(handle->snapshot.state)) {
        return THVD1450_TRANSPORT_ERROR_BUSY;
    }
    if (handle->snapshot.state != THVD1450_TRANSPORT_STATE_RX_IDLE) {
        return THVD1450_TRANSPORT_ERROR_INVALID_STATE;
    }
    uint32_t id = handle->snapshot.operation_id + UINT32_C(1);
    if (id == 0U) {
        id = 1U;
    }
    handle->tx = (thvd1450_uart_tx_t){request->data, request->length, id};
    handle->snapshot.operation_id = id;
    handle->snapshot.tx_buffer_owned = true;
    handle->snapshot.rx_ready = false;
    handle->transaction_start_us = thvd1450_transport_now(handle);
    handle->transaction_timeout_ticks = request->timeout_ticks;
    handle->abort_requested = false;
    handle->pending_result = THVD1450_TRANSPORT_RESULT_NONE;
    if (thvd1450_transport_auto(handle)) {
        thvd1450_transport_auto_reset(handle);
    }
    thvd1450_transport_enter(handle, THVD1450_TRANSPORT_STATE_TX_PREPARE);
    return THVD1450_TRANSPORT_OK;
}

/* =========================================================================
 * API 03: thvd1450_transport_abort
 * ========================================================================= */
thvd1450_transport_status_t thvd1450_transport_abort(thvd1450_transport_handle_t *handle)
{
    if (handle == NULL) {
        return THVD1450_TRANSPORT_ERROR_INVALID_ARG;
    }
    if (handle->snapshot.state == THVD1450_TRANSPORT_STATE_UNINITIALIZED) {
        return THVD1450_TRANSPORT_ERROR_NOT_INITIALIZED;
    }
    if (handle->snapshot.state == THVD1450_TRANSPORT_STATE_ABORTING) {
        return THVD1450_TRANSPORT_OK;
    }
    if (!thvd1450_transport_active(handle->snapshot.state)) {
        return THVD1450_TRANSPORT_ERROR_INVALID_STATE;
    }
    handle->abort_requested = true;
    return THVD1450_TRANSPORT_OK;
}

/* =========================================================================
 * API 04: thvd1450_transport_recover
 * ========================================================================= */
thvd1450_transport_status_t thvd1450_transport_recover(thvd1450_transport_handle_t *handle)
{
    if (handle == NULL) {
        return THVD1450_TRANSPORT_ERROR_INVALID_ARG;
    }
    if (handle->snapshot.state == THVD1450_TRANSPORT_STATE_UNINITIALIZED) {
        return THVD1450_TRANSPORT_ERROR_NOT_INITIALIZED;
    }
    if (handle->terminal_pending) {
        return THVD1450_TRANSPORT_ERROR_BUSY;
    }
    if (handle->snapshot.state != THVD1450_TRANSPORT_STATE_FAULT) {
        return THVD1450_TRANSPORT_ERROR_INVALID_STATE;
    }
    thvd1450_transport_reset_cleanup(handle);
    thvd1450_transport_enter(handle, THVD1450_TRANSPORT_STATE_RECOVERING);
    return THVD1450_TRANSPORT_OK;
}

/* =========================================================================
 * API 05: thvd1450_transport_get_state
 * ========================================================================= */
thvd1450_transport_status_t thvd1450_transport_get_state(
    const thvd1450_transport_handle_t *handle,
    thvd1450_transport_snapshot_t *snapshot
)
{
    if (handle == NULL || snapshot == NULL) {
        return THVD1450_TRANSPORT_ERROR_INVALID_ARG;
    }
    *snapshot = handle->snapshot;
    return THVD1450_TRANSPORT_OK;
}

/* =========================================================================
 * API 06: thvd1450_transport_take_event
 * ========================================================================= */
thvd1450_transport_status_t thvd1450_transport_take_event(
    thvd1450_transport_handle_t *handle,
    thvd1450_transport_event_t *event
)
{
    if (handle == NULL || event == NULL) {
        return THVD1450_TRANSPORT_ERROR_INVALID_ARG;
    }
    if (handle->snapshot.state == THVD1450_TRANSPORT_STATE_UNINITIALIZED) {
        return THVD1450_TRANSPORT_ERROR_NOT_INITIALIZED;
    }
    if (handle->terminal_pending) {
        *event = handle->terminal_event;
        handle->terminal_pending = false;
        return THVD1450_TRANSPORT_OK;
    }
    if (handle->rx_flags == 0U) {
        return THVD1450_TRANSPORT_ERROR_NO_DATA;
    }
    *event = (thvd1450_transport_event_t){
        .type = THVD1450_TRANSPORT_EVENT_RX_ACTIVITY,
        .timestamp_us = thvd1450_transport_now(handle), .rx_flags = handle->rx_flags,
        .rx_ready = handle->snapshot.rx_ready,
        .bus_release_confirmed = handle->snapshot.bus_release_confirmed,
        .cleanup_failed = handle->snapshot.cleanup_failed
    };
    handle->rx_flags = 0U;
    return THVD1450_TRANSPORT_OK;
}

/* =========================================================================
 * API 07: thvd1450_transport_read
 * ========================================================================= */
thvd1450_transport_status_t thvd1450_transport_read(
    thvd1450_transport_handle_t *handle,
    uint8_t *data,
    size_t capacity,
    size_t *count
)
{
    if (handle == NULL || data == NULL || count == NULL || capacity == 0U) {
        return THVD1450_TRANSPORT_ERROR_INVALID_ARG;
    }
    const thvd1450_transport_state_t state = handle->snapshot.state;
    if (state == THVD1450_TRANSPORT_STATE_UNINITIALIZED) {
        return THVD1450_TRANSPORT_ERROR_NOT_INITIALIZED;
    }
    const thvd1450_uart_port_t *p = handle->binding.uart;
    if (p->ops.read_rx == NULL) {
        return THVD1450_TRANSPORT_ERROR_UNSUPPORTED;
    }
    if (capacity > p->max_rx_read) {
        return THVD1450_TRANSPORT_ERROR_INVALID_ARG;
    }
    if (state != THVD1450_TRANSPORT_STATE_RX_IDLE && !thvd1450_transport_active(state)) {
        return THVD1450_TRANSPORT_ERROR_INVALID_STATE;
    }
    size_t n = 0U;
    if (p->ops.read_rx(p->context, data, capacity, &n) != THVD1450_UART_OK || n > capacity) {
        handle->rx_flags |= THVD1450_UART_RX_ERROR;
        return THVD1450_TRANSPORT_ERROR_PORT;
    }
    *count = n;
    return THVD1450_TRANSPORT_OK;
}

/* =========================================================================
 * API 08: thvd1450_transport_has_pending
 * ========================================================================= */

/* Waiting for the core is different from waiting for UART or a backend retry. */
static bool thvd1450_transport_waiting_core(const thvd1450_transport_handle_t *h)
{
    return (h->snapshot.state == THVD1450_TRANSPORT_STATE_TX_ENABLE_WAIT ||
        h->snapshot.state == THVD1450_TRANSPORT_STATE_RX_RECOVERY) &&
        h->phase == THVD1450_TRANSPORT_PHASE_SECOND;
}

bool thvd1450_transport_has_pending(const thvd1450_transport_handle_t *handle)
{
    if (handle == NULL || handle->snapshot.state == THVD1450_TRANSPORT_STATE_UNINITIALIZED) {
        return false;
    }
    const thvd1450_transport_state_t state = handle->snapshot.state;
    if (handle->terminal_pending || handle->rx_flags != 0U) {
        return true;
    }
    if (state == THVD1450_TRANSPORT_STATE_FAULT) {
        return false;
    }
    const thvd1450_uart_port_t *p = handle->binding.uart;
    /* Without a non-consuming event hint, conservatively request periodic service. */
    if (handle->abort_requested || p->ops.has_events == NULL || p->ops.has_events(p->context) ||
        (thvd1450_transport_active(state) && thvd1450_transport_tx_expired(handle))) {
        return true;
    }
    if (thvd1450_transport_auto(handle)) {
        return thvd1450_transport_active(state) || thvd1450_transport_cleanup_state(state);
    }
    if (thvd1450_transport_waiting_core(handle)) {
        return thvd1450_has_pending(handle->binding.core);
    }
    if (state == THVD1450_TRANSPORT_STATE_TX_ACTIVE) {
        return handle->phase == THVD1450_TRANSPORT_PHASE_FIRST;
    }
    if (state == THVD1450_TRANSPORT_STATE_TX_HOLD_WAIT) {
        return handle->snapshot.tx_buffer_owned || thvd1450_transport_hold_elapsed(handle);
    }
    return thvd1450_transport_active(state) || thvd1450_transport_cleanup_state(state);
}

/* =========================================================================
 * API 09: thvd1450_transport_next_deadline
 * ========================================================================= */

/* Compare remaining durations, never raw wrapped absolute timestamps. */
static uint32_t thvd1450_transport_min(uint32_t a, uint32_t b)
{
    return a < b ? a : b;
}

/* Include only active clocks; the core checks elapsed internally. */
static uint32_t thvd1450_transport_remaining_deadline(
    const thvd1450_transport_handle_t *h,
    uint32_t now
)
{
    const thvd1450_transport_state_t state = h->snapshot.state;
    uint32_t left = UINT32_MAX;
    if (thvd1450_transport_active(state)) {
        left = thvd1450_transport_remaining(now, h->transaction_start_us,
            h->transaction_timeout_ticks);
    } else if (thvd1450_transport_cleanup_state(state)) {
        left = thvd1450_transport_remaining(now, h->cleanup_start_us,
            h->config.cleanup_timeout_ticks);
    }
    if (thvd1450_transport_auto(h)) {
        if (h->auto_idle_seen && (thvd1450_transport_active(state) ||
            thvd1450_transport_cleanup_state(state))) {
            if (!h->auto_rx_guard_done) {
                left = thvd1450_transport_min(left, thvd1450_transport_remaining(now,
                    h->auto_idle_start_us, h->auto_rx_ticks));
            }
            if (!h->snapshot.bus_release_confirmed) {
                left = thvd1450_transport_min(left, thvd1450_transport_remaining(now,
                    h->auto_idle_start_us, h->auto_disable_ticks));
            }
        }
        return left;
    }
    if (state == THVD1450_TRANSPORT_STATE_TX_HOLD_WAIT) {
        left = thvd1450_transport_min(left,
            thvd1450_transport_remaining(now, h->hold_start_us, h->hold_ticks));
    }
    uint32_t deadline;
    if ((thvd1450_transport_active(state) || thvd1450_transport_cleanup_state(state)) &&
        thvd1450_next_deadline(h->binding.core, &deadline) == THVD1450_OK) {
        const uint32_t delta = thvd1450_has_pending(h->binding.core) ? 0U :
            (uint32_t)(deadline - now);
        left = thvd1450_transport_min(left, delta);
    }
    return left;
}

thvd1450_transport_status_t thvd1450_transport_next_deadline(
    const thvd1450_transport_handle_t *handle,
    thvd1450_time_t *deadline_us
)
{
    if (handle == NULL || deadline_us == NULL) {
        return THVD1450_TRANSPORT_ERROR_INVALID_ARG;
    }
    if (handle->snapshot.state == THVD1450_TRANSPORT_STATE_UNINITIALIZED) {
        return THVD1450_TRANSPORT_ERROR_NOT_INITIALIZED;
    }
    const uint32_t now = thvd1450_transport_now(handle);
    const uint32_t left = thvd1450_transport_remaining_deadline(handle, now);
    if (left == UINT32_MAX) {
        return THVD1450_TRANSPORT_ERROR_NO_DATA;
    }
    *deadline_us = (uint32_t)(now + left);
    return THVD1450_TRANSPORT_OK;
}

/* =========================================================================
 * API 11: thvd1450_transport_init_auto_de
 * ========================================================================= */

/* Reject an invalid physical policy or insufficient peripheral capability. */
static thvd1450_transport_status_t thvd1450_transport_auto_validate(
    const thvd1450_auto_de_config_t *cfg,
    const thvd1450_auto_de_port_t *p
)
{
    if (p->clock_port == NULL || p->uart == NULL || p->query_direction_idle == NULL ||
        p->clock_port->ops.get_time_us == NULL ||
        p->clock_port->tick_max_hz < THVD1450_TIMEBASE_NOMINAL_HZ ||
        !thvd1450_transport_valid_uart(p->uart) || cfg->cleanup_timeout_ticks == 0U ||
        cfg->cleanup_timeout_ticks > THVD1450_INTERVAL_MAX_TICKS ||
        cfg->timing.tx_enable_us < THVD1450_TX_ENABLE_MIN_US ||
        cfg->timing.rx_enable_us < THVD1450_RX_ENABLE_MIN_US ||
        cfg->timing.disable_us < THVD1450_DISABLE_MIN_US ||
        cfg->tx_hold_us < THVD1450_TX_HOLD_MIN_US) {
        return THVD1450_TRANSPORT_ERROR_INVALID_ARG;
    }
    if (cfg->control != THVD1450_CTRL_TIED ||
        (uint64_t)cfg->timing.tx_enable_us * UINT64_C(1000) > p->assertion_min_ns ||
        (uint64_t)cfg->tx_hold_us * UINT64_C(1000) > p->hold_min_ns) {
        return THVD1450_TRANSPORT_ERROR_UNSUPPORTED;
    }
    return THVD1450_TRANSPORT_OK;
}

thvd1450_transport_status_t thvd1450_transport_init_auto_de(
    thvd1450_transport_handle_t *handle,
    const thvd1450_auto_de_config_t *config,
    const thvd1450_auto_de_port_t *port
)
{
    if (handle == NULL || config == NULL || port == NULL) {
        return THVD1450_TRANSPORT_ERROR_INVALID_ARG;
    }
    if (handle->snapshot.state != THVD1450_TRANSPORT_STATE_UNINITIALIZED) {
        return THVD1450_TRANSPORT_ERROR_INVALID_STATE;
    }
    const thvd1450_transport_status_t status = thvd1450_transport_auto_validate(config, port);
    if (status != THVD1450_TRANSPORT_OK) {
        return status;
    }
    uint32_t rx;
    uint32_t disable;
    const uint32_t hz = port->clock_port->tick_max_hz;
    if (!thvd1450_transport_guard_ticks(config->timing.rx_enable_us, hz, &rx) ||
        !thvd1450_transport_guard_ticks(config->timing.disable_us, hz, &disable)) {
        return THVD1450_TRANSPORT_ERROR_INVALID_ARG;
    }
    *handle = (thvd1450_transport_handle_t){
        .binding = {.clock_port = port->clock_port, .uart = port->uart},
        .config = {.tx_mode = THVD1450_MODE_TX, .tx_hold_us = config->tx_hold_us,
            .cleanup_timeout_ticks = config->cleanup_timeout_ticks},
        .direction = THVD1450_DIRECTION_HARDWARE_AUTO, .auto_de = port,
        .auto_rx_ticks = rx, .auto_disable_ticks = disable
    };
    thvd1450_transport_enter(handle, THVD1450_TRANSPORT_STATE_INITIALIZING);
    handle->cleanup_start_us = thvd1450_transport_now(handle);
    return THVD1450_TRANSPORT_OK;
}

/* =========================================================================
 * API 10: thvd1450_transport_process
 * ========================================================================= */

/* Treat only OK as a completed asynchronous port step. */
static bool thvd1450_transport_retryable(thvd1450_uart_status_t status)
{
    return status == THVD1450_UART_PENDING || status == THVD1450_UART_BUSY;
}

/* Observe stable inactive direction, then independently time disable and RX readiness. */
static thvd1450_uart_status_t thvd1450_transport_auto_idle(thvd1450_transport_handle_t *h)
{
    bool idle = false;
    const thvd1450_auto_de_port_t *p = h->auto_de;
    const thvd1450_uart_status_t r = p->query_direction_idle(p->uart->context,
        h->snapshot.operation_id, &idle);
    if (r != THVD1450_UART_OK || !idle) {
        const bool lost = h->auto_idle_seen;
        thvd1450_transport_auto_reset(h);
        return r != THVD1450_UART_OK || lost ? THVD1450_UART_ERROR : THVD1450_UART_PENDING;
    }
    const uint32_t now = thvd1450_transport_now(h);
    if (!h->auto_idle_seen) {
        h->auto_idle_start_us = now;
        h->auto_idle_seen = true;
    }
    h->snapshot.bus_release_confirmed = thvd1450_transport_remaining(now,
        h->auto_idle_start_us, h->auto_disable_ticks) == 0U;
    h->auto_rx_guard_done = thvd1450_transport_remaining(now,
        h->auto_idle_start_us, h->auto_rx_ticks) == 0U;
    return h->snapshot.bus_release_confirmed && h->auto_rx_guard_done ?
        THVD1450_UART_OK : THVD1450_UART_PENDING;
}

/* Start cleanup before any further normal core step can assert DE. */
static void thvd1450_transport_begin_abort(
    thvd1450_transport_handle_t *h,
    thvd1450_transport_result_t result
)
{
    h->pending_result = result;
    h->abort_requested = false;
    thvd1450_transport_reset_cleanup(h);
    thvd1450_transport_enter(h, THVD1450_TRANSPORT_STATE_ABORTING);
}

/* Supersede normal mode work; fault recovery is attempted at most once per episode. */
static void thvd1450_transport_cleanup_core(thvd1450_transport_handle_t *h)
{
    thvd1450_transport_drain_core(h);
    const thvd1450_snapshot_t s = thvd1450_transport_core_state(h);
    if (s.state == THVD1450_STATE_FAULT) {
        if (!h->core_recover_attempted) {
            const thvd1450_status_t r = thvd1450_recover(h->binding.core);
            if (r != THVD1450_ERROR_BUSY) {
                h->core_recover_attempted = true;
                h->core_cancel_started = true;
            } else {
                thvd1450_process(h->binding.core);
            }
        } else {
            thvd1450_process(h->binding.core);
        }
    } else if (!h->core_cancel_started) {
        const thvd1450_status_t r = thvd1450_abort_to_rx(h->binding.core);
        h->core_cancel_started = r == THVD1450_OK || r == THVD1450_ERROR_PORT;
    } else {
        thvd1450_process(h->binding.core);
    }
    thvd1450_transport_drain_core(h);
    (void)thvd1450_transport_core_state(h);
}

/* Quiescence is positive independent evidence, even after a partial start failure. */
static thvd1450_uart_status_t thvd1450_transport_quiescence(thvd1450_transport_handle_t *h)
{
    const thvd1450_uart_port_t *p = h->binding.uart;
    bool quiescent = false;
    const thvd1450_uart_status_t r = p->ops.query_quiescent(p->context,
        h->snapshot.operation_id, &quiescent);
    if (r == THVD1450_UART_OK && quiescent) {
        h->snapshot.tx_buffer_owned = false;
        h->cleanup_quiescent = true;
    }
    return r;
}

/* UART stop and RX suppression proceed regardless of GPIO failures. */
static void thvd1450_transport_cleanup_uart(thvd1450_transport_handle_t *h)
{
    const thvd1450_uart_port_t *p = h->binding.uart;
    if (!h->uart_abort_done) {
        h->uart_abort_done = p->ops.request_abort(p->context, h->snapshot.operation_id) ==
            THVD1450_UART_OK;
    }
    if (!h->cleanup_quiescent) {
        (void)thvd1450_transport_quiescence(h);
    }
    if (!h->cleanup_suppressed) {
        h->cleanup_suppressed = p->ops.configure_rx(p->context, THVD1450_UART_RX_SUPPRESS) ==
            THVD1450_UART_OK;
    }
}

/* Report incomplete cleanup without releasing a still-accessible buffer. */
static void thvd1450_transport_fail_cleanup(thvd1450_transport_handle_t *h)
{
    const thvd1450_uart_port_t *p = h->binding.uart;
    const bool tx = h->snapshot.state == THVD1450_TRANSPORT_STATE_ABORTING;
    const bool recovery = h->snapshot.state == THVD1450_TRANSPORT_STATE_RECOVERING;
    if (thvd1450_transport_auto(h)) {
        if (!tx && !recovery) {
            thvd1450_transport_auto_reset(h);
        }
        if (!h->snapshot.bus_release_confirmed) {
            /* Last bounded release attempt; never infer idle from the abort return. */
            (void)p->ops.request_abort(p->context, h->snapshot.operation_id);
        }
    }
    (void)p->ops.configure_rx(p->context, THVD1450_UART_RX_SUPPRESS);
    h->snapshot.rx_ready = false;
    h->snapshot.cleanup_failed = true;
    thvd1450_transport_enter(h, THVD1450_TRANSPORT_STATE_FAULT);
    const thvd1450_transport_event_type_t type = tx ? THVD1450_TRANSPORT_EVENT_TX_RESULT :
        recovery ? THVD1450_TRANSPORT_EVENT_RECOVERY_RESULT : THVD1450_TRANSPORT_EVENT_FAULT;
    thvd1450_transport_publish(h, type, tx ? h->pending_result : THVD1450_TRANSPORT_RESULT_ERROR);
}

/* Commit cleanup only after safe core state, quiescence and RX policy all agree. */
static void thvd1450_transport_finish_cleanup(thvd1450_transport_handle_t *h)
{
    const bool tx = h->snapshot.state == THVD1450_TRANSPORT_STATE_ABORTING;
    thvd1450_transport_enter(h, THVD1450_TRANSPORT_STATE_RX_IDLE);
    thvd1450_transport_publish(h, tx ? THVD1450_TRANSPORT_EVENT_TX_RESULT :
        THVD1450_TRANSPORT_EVENT_RECOVERY_RESULT, tx ? h->pending_result :
        THVD1450_TRANSPORT_RESULT_SUCCESS);
}

/* Automatic cleanup uses peripheral abort, not core cancellation or GPIO writes. */
static void thvd1450_transport_cleanup_auto(thvd1450_transport_handle_t *h, bool events_ok)
{
    if (h->phase != THVD1450_TRANSPORT_PHASE_FIRST && thvd1450_transport_cleanup_expired(h)) {
        thvd1450_transport_fail_cleanup(h);
        return;
    }
    if (!h->snapshot.rx_ready) {
        thvd1450_transport_cleanup_uart(h);
    }
    h->phase = THVD1450_TRANSPORT_PHASE_SECOND;
    const thvd1450_uart_status_t idle = thvd1450_transport_auto_idle(h);
    if (idle == THVD1450_UART_ERROR) {
        /* An earlier abort acknowledgement cannot substitute for lost idle evidence. */
        h->uart_abort_done = false;
    }
    if (thvd1450_transport_cleanup_expired(h)) {
        thvd1450_transport_fail_cleanup(h);
        return;
    }
    if (idle != THVD1450_UART_OK || !h->uart_abort_done || !h->cleanup_quiescent ||
        !h->cleanup_suppressed || !events_ok) {
        if (h->snapshot.rx_ready && idle != THVD1450_UART_OK) {
            thvd1450_transport_fail_cleanup(h);
        }
        return;
    }
    if (h->snapshot.rx_ready) {
        thvd1450_transport_finish_cleanup(h);
        return;
    }
    const thvd1450_uart_port_t *p = h->binding.uart;
    h->snapshot.rx_ready = p->ops.configure_rx(p->context, THVD1450_UART_RX_REMOTE) ==
        THVD1450_UART_OK;
}

/* Service release first, and bound every cleanup episode by its own deadline. */
static void thvd1450_transport_cleanup(thvd1450_transport_handle_t *h, bool events_ok)
{
    if (thvd1450_transport_auto(h)) {
        thvd1450_transport_cleanup_auto(h, events_ok);
        return;
    }
    if (h->phase == THVD1450_TRANSPORT_PHASE_FIRST) {
        /* Even a delayed first service attempts release before reporting failure. */
        thvd1450_transport_cleanup_core(h);
        thvd1450_transport_cleanup_uart(h);
        h->phase = THVD1450_TRANSPORT_PHASE_SECOND;
    } else if (thvd1450_transport_cleanup_expired(h)) {
        thvd1450_transport_fail_cleanup(h);
        return;
    } else if (!h->snapshot.rx_ready) {
        thvd1450_transport_cleanup_core(h);
        thvd1450_transport_cleanup_uart(h);
    }
    if (thvd1450_transport_cleanup_expired(h)) {
        thvd1450_transport_fail_cleanup(h);
        return;
    }
    const thvd1450_snapshot_t s = thvd1450_transport_core_state(h);
    if (!h->uart_abort_done || !h->cleanup_quiescent || !h->cleanup_suppressed ||
        !s.ready_valid || s.ready_mode != THVD1450_MODE_RX || !s.release_confirmed) {
        return;
    }
    if (h->snapshot.rx_ready) {
        if (events_ok) {
            thvd1450_transport_finish_cleanup(h);
        }
        return;
    }
    if (!events_ok) {
        return;
    }
    const thvd1450_uart_port_t *p = h->binding.uart;
    h->snapshot.rx_ready = p->ops.configure_rx(p->context, THVD1450_UART_RX_REMOTE) ==
        THVD1450_UART_OK;
    /* Commit on a later service after a fresh event/deadline check. */
}

/* Process the initial RX setup without assuming successful port configuration. */
static void thvd1450_transport_initializing(thvd1450_transport_handle_t *h)
{
    if (thvd1450_transport_cleanup_expired(h)) {
        thvd1450_transport_fail_cleanup(h);
        return;
    }
    if (thvd1450_transport_auto(h)) {
        const thvd1450_uart_status_t idle = thvd1450_transport_auto_idle(h);
        if (idle == THVD1450_UART_ERROR) {
            thvd1450_transport_fail_cleanup(h);
            return;
        }
        if (idle != THVD1450_UART_OK) {
            return;
        }
    }
    if (h->snapshot.rx_ready) {
        thvd1450_transport_enter(h, THVD1450_TRANSPORT_STATE_RX_IDLE);
        thvd1450_transport_publish(h, THVD1450_TRANSPORT_EVENT_RX_READY,
            THVD1450_TRANSPORT_RESULT_SUCCESS);
        return;
    }
    const thvd1450_uart_port_t *p = h->binding.uart;
    const thvd1450_uart_status_t r = p->ops.configure_rx(p->context, THVD1450_UART_RX_REMOTE);
    if (r == THVD1450_UART_OK) {
        h->snapshot.rx_ready = true;
    } else if (!thvd1450_transport_retryable(r)) {
        thvd1450_transport_fail_cleanup(h);
    }
}

/* Suppress local echo before asserting DE, and prepare one generation idempotently. */
static bool thvd1450_transport_prepare(thvd1450_transport_handle_t *h)
{
    const thvd1450_uart_port_t *p = h->binding.uart;
    if (h->phase == THVD1450_TRANSPORT_PHASE_FIRST) {
        const thvd1450_uart_status_t r = p->ops.configure_rx(p->context, THVD1450_UART_RX_SUPPRESS);
        if (r == THVD1450_UART_OK) {
            h->phase = THVD1450_TRANSPORT_PHASE_SECOND;
        }
        return r == THVD1450_UART_OK || thvd1450_transport_retryable(r);
    }
    const thvd1450_uart_status_t r = p->ops.prepare_tx(p->context, h->snapshot.operation_id);
    if (r == THVD1450_UART_OK) {
        thvd1450_transport_enter(h, thvd1450_transport_auto(h) ?
            THVD1450_TRANSPORT_STATE_TX_ACTIVE : THVD1450_TRANSPORT_STATE_TX_ENABLE_WAIT);
    }
    return r == THVD1450_UART_OK || thvd1450_transport_retryable(r);
}

/* Request and service the core until it publishes readiness; never trust a request alone. */
static bool thvd1450_transport_mode_step(thvd1450_transport_handle_t *h, thvd1450_mode_t mode)
{
    if (h->phase == THVD1450_TRANSPORT_PHASE_FIRST) {
        if (thvd1450_request_mode(h->binding.core, mode) != THVD1450_OK) {
            return false;
        }
        h->phase = THVD1450_TRANSPORT_PHASE_SECOND;
        return true;
    }
    thvd1450_process(h->binding.core);
    thvd1450_transport_drain_core(h);
    const thvd1450_snapshot_t s = thvd1450_transport_core_state(h);
    if (s.state == THVD1450_STATE_FAULT) {
        return false;
    }
    if (s.ready_valid && s.ready_mode == mode) {
        h->phase = THVD1450_TRANSPORT_PHASE_THIRD;
    }
    return true;
}

/* Transition to UART start only when the physical TX path is ready. */
static bool thvd1450_transport_enable(thvd1450_transport_handle_t *h)
{
    if (!thvd1450_transport_mode_step(h, h->config.tx_mode)) {
        return false;
    }
    if (h->phase == THVD1450_TRANSPORT_PHASE_THIRD) {
        thvd1450_transport_enter(h, THVD1450_TRANSPORT_STATE_TX_ACTIVE);
    }
    return true;
}

/* A BUSY start has no side effects; accepted start is never repeated. */
static bool thvd1450_transport_start(thvd1450_transport_handle_t *h)
{
    if (h->phase != THVD1450_TRANSPORT_PHASE_FIRST) {
        return true;
    }
    const thvd1450_uart_port_t *p = h->binding.uart;
    const thvd1450_uart_status_t r = p->ops.start_tx(p->context, &h->tx);
    if (r == THVD1450_UART_OK) {
        h->phase = THVD1450_TRANSPORT_PHASE_SECOND;
    }
    return r == THVD1450_UART_OK || r == THVD1450_UART_BUSY;
}

/* Software holds DE; automatic direction independently verifies idle and RX guards. */
static bool thvd1450_transport_hold(thvd1450_transport_handle_t *h)
{
    if (h->snapshot.tx_buffer_owned &&
        thvd1450_transport_quiescence(h) != THVD1450_UART_OK) {
        return false;
    }
    if (thvd1450_transport_auto(h)) {
        const thvd1450_uart_status_t idle = thvd1450_transport_auto_idle(h);
        if (idle == THVD1450_UART_ERROR) {
            return false;
        }
        if (idle == THVD1450_UART_OK && !h->snapshot.tx_buffer_owned) {
            thvd1450_transport_enter(h, THVD1450_TRANSPORT_STATE_RX_RECOVERY);
        }
        return true;
    }
    if (!h->snapshot.tx_buffer_owned && thvd1450_transport_hold_elapsed(h)) {
        thvd1450_transport_enter(h, THVD1450_TRANSPORT_STATE_RX_RECOVERY);
    }
    return true;
}

/* Establish remote acceptance after physical RX readiness; commit after fresh event sampling. */
static bool thvd1450_transport_return_rx(thvd1450_transport_handle_t *h)
{
    if (thvd1450_transport_auto(h)) {
        if (thvd1450_transport_auto_idle(h) != THVD1450_UART_OK) {
            return false;
        }
        if (h->phase == THVD1450_TRANSPORT_PHASE_FIRST) {
            h->phase = THVD1450_TRANSPORT_PHASE_THIRD;
        }
    } else if (h->phase < THVD1450_TRANSPORT_PHASE_THIRD) {
        return thvd1450_transport_mode_step(h, THVD1450_MODE_RX);
    }
    if (h->phase == THVD1450_TRANSPORT_PHASE_FOURTH) {
        thvd1450_transport_enter(h, THVD1450_TRANSPORT_STATE_RX_IDLE);
        thvd1450_transport_publish(h, THVD1450_TRANSPORT_EVENT_TX_RESULT,
            THVD1450_TRANSPORT_RESULT_SUCCESS);
        return true;
    }
    const thvd1450_uart_port_t *p = h->binding.uart;
    const thvd1450_uart_status_t r = p->ops.configure_rx(p->context, THVD1450_UART_RX_REMOTE);
    if (r == THVD1450_UART_OK) {
        h->snapshot.rx_ready = true;
        h->phase = THVD1450_TRANSPORT_PHASE_FOURTH;
    }
    return r == THVD1450_UART_OK || thvd1450_transport_retryable(r);
}

/* Each normal call performs at most one bounded state-specific operation. */
static bool thvd1450_transport_normal(thvd1450_transport_handle_t *h)
{
    switch (h->snapshot.state) {
    case THVD1450_TRANSPORT_STATE_TX_PREPARE:
        return thvd1450_transport_prepare(h);
    case THVD1450_TRANSPORT_STATE_TX_ENABLE_WAIT:
        return thvd1450_transport_enable(h);
    case THVD1450_TRANSPORT_STATE_TX_ACTIVE:
        return thvd1450_transport_start(h);
    case THVD1450_TRANSPORT_STATE_TX_HOLD_WAIT:
        return thvd1450_transport_hold(h);
    case THVD1450_TRANSPORT_STATE_RX_RECOVERY:
        return thvd1450_transport_return_rx(h);
    default:
        return false;
    }
}

/* Consume one atomic backend record; stale TX generations cannot complete a transaction. */
static bool thvd1450_transport_events(thvd1450_transport_handle_t *h, uint32_t *tx_flags)
{
    const thvd1450_uart_port_t *p = h->binding.uart;
    thvd1450_uart_events_t e = {0};
    *tx_flags = 0U;
    if (p->ops.take_events(p->context, &e) != THVD1450_UART_OK) {
        return false;
    }
    h->rx_flags |= e.rx_flags & (THVD1450_UART_RX_DATA | THVD1450_UART_RX_OVERFLOW |
        THVD1450_UART_RX_ERROR);
    if (e.tx_id == h->snapshot.operation_id && e.tx_id != 0U) {
        *tx_flags = e.tx_flags;
    }
    return true;
}

/* Preserve primary failure precedence before advancing any normal TX step. */
static void thvd1450_transport_active_step(
    thvd1450_transport_handle_t *h,
    bool events_ok,
    uint32_t flags
)
{
    if (!events_ok || (flags & THVD1450_UART_TX_ERROR) != 0U) {
        thvd1450_transport_begin_abort(h, THVD1450_TRANSPORT_RESULT_ERROR);
    } else if (thvd1450_transport_tx_expired(h)) {
        thvd1450_transport_begin_abort(h, THVD1450_TRANSPORT_RESULT_TIMEOUT);
    } else if (h->snapshot.state == THVD1450_TRANSPORT_STATE_TX_ACTIVE &&
        h->phase == THVD1450_TRANSPORT_PHASE_SECOND &&
        (flags & THVD1450_UART_TX_WIRE_DONE) != 0U) {
        h->hold_start_us = thvd1450_transport_now(h);
        thvd1450_transport_enter(h, THVD1450_TRANSPORT_STATE_TX_HOLD_WAIT);
    } else if (!thvd1450_transport_normal(h)) {
        thvd1450_transport_begin_abort(h, THVD1450_TRANSPORT_RESULT_ERROR);
    }
    if (h->snapshot.state == THVD1450_TRANSPORT_STATE_ABORTING) {
        thvd1450_transport_cleanup(h, events_ok);
    }
}

void thvd1450_transport_process(thvd1450_transport_handle_t *handle)
{
    if (handle == NULL || handle->snapshot.state == THVD1450_TRANSPORT_STATE_UNINITIALIZED ||
        handle->snapshot.state == THVD1450_TRANSPORT_STATE_FAULT || handle->terminal_pending) {
        return;
    }
    if (handle->abort_requested && thvd1450_transport_active(handle->snapshot.state)) {
        thvd1450_transport_begin_abort(handle, THVD1450_TRANSPORT_RESULT_ABORTED);
        thvd1450_transport_cleanup(handle, false);
        return;
    }
    uint32_t flags;
    const bool events_ok = thvd1450_transport_events(handle, &flags);
    if (thvd1450_transport_active(handle->snapshot.state)) {
        thvd1450_transport_active_step(handle, events_ok, flags);
    } else if (handle->snapshot.state == THVD1450_TRANSPORT_STATE_ABORTING ||
        handle->snapshot.state == THVD1450_TRANSPORT_STATE_RECOVERING) {
        thvd1450_transport_cleanup(handle, events_ok);
    } else if (!events_ok) {
        thvd1450_transport_fail_cleanup(handle);
    } else if (handle->snapshot.state == THVD1450_TRANSPORT_STATE_INITIALIZING) {
        thvd1450_transport_initializing(handle);
    }
}
