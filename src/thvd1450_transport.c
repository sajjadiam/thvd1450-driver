/* Portable asynchronous UART transport; no MCU-specific dependencies. */
#include "thvd1450_transport.h"

enum {
    PHASE_FIRST = 0,
    PHASE_SECOND,
    PHASE_THIRD
};

/* Read the exact same counter as the bound transceiver. */
static uint32_t thvd1450_transport_now(const thvd1450_transport_handle_t *h)
{
    const thvd1450_port_t *p = h->binding.clock_port;
    return p->ops.get_time_us(p->context);
}

/* Relative durations are bounded to half the counter range. */
static uint32_t thvd1450_transport_remaining(uint32_t now, uint32_t start, uint32_t ticks)
{
    const uint32_t elapsed = now - start;
    return elapsed >= ticks ? 0U : ticks - elapsed;
}

/* Return true for a normal accepted TX, excluding cleanup. */
static bool thvd1450_transport_active(const thvd1450_transport_handle_t *h)
{
    return h->snapshot.state >= THVD1450_TRANSPORT_STATE_TX_PREPARE &&
        h->snapshot.state <= THVD1450_TRANSPORT_STATE_RX_RECOVERY;
}

/* Return true for bounded failure cleanup or explicit recovery. */
static bool thvd1450_transport_cleaning(const thvd1450_transport_handle_t *h)
{
    return h->snapshot.state == THVD1450_TRANSPORT_STATE_ABORTING ||
        h->snapshot.state == THVD1450_TRANSPORT_STATE_RECOVERING;
}

/* Keep state transitions and their local phase changes together. */
static void thvd1450_transport_enter(
    thvd1450_transport_handle_t *h,
    thvd1450_transport_state_t state
)
{
    h->snapshot.state = state;
    h->phase = PHASE_FIRST;
}

/* Refresh conservative bus-release evidence from the core. */
static thvd1450_snapshot_t thvd1450_transport_core_state(thvd1450_transport_handle_t *h)
{
    thvd1450_snapshot_t s = {0};
    (void)thvd1450_get_state(h->binding.core, &s);
    h->snapshot.bus_release_confirmed = s.release_confirmed;
    return s;
}

/* Consume the exclusively owned core event slot, if occupied. */
static void thvd1450_transport_drain_core(thvd1450_transport_handle_t *h)
{
    thvd1450_event_t e;
    (void)thvd1450_take_event(h->binding.core, &e);
}

/* Service the core once and retain its latest readiness evidence. */
static thvd1450_snapshot_t thvd1450_transport_service_core(thvd1450_transport_handle_t *h)
{
    thvd1450_process(h->binding.core);
    thvd1450_transport_drain_core(h);
    return thvd1450_transport_core_state(h);
}

/* Commit exactly one retained terminal event for an admitted operation. */
static void thvd1450_transport_publish(
    thvd1450_transport_handle_t *h,
    thvd1450_transport_event_type_t type,
    thvd1450_transport_result_t result
)
{
    h->snapshot.last_result = result;
    h->terminal_event = (thvd1450_transport_event_t){
        .type = type,
        .result = result,
        .operation_id = h->snapshot.operation_id,
        .timestamp_us = thvd1450_transport_now(h),
        .buffer_released = h->snapshot.operation_id != 0U && !h->snapshot.tx_buffer_owned,
        .bus_release_confirmed = h->snapshot.bus_release_confirmed,
        .rx_ready = h->snapshot.rx_ready,
        .cleanup_failed = h->snapshot.cleanup_failed
    };
    h->terminal_pending = true;
}

/* Enter failure cleanup without performing a pending normal GPIO step. */
static void thvd1450_transport_begin_cleanup(
    thvd1450_transport_handle_t *h,
    thvd1450_transport_result_t result
)
{
    h->pending_result = result;
    h->cleanup_start_us = thvd1450_transport_now(h);
    h->snapshot.rx_ready = false;
    h->abort_requested = false;
    h->release_started = false;
    h->uart_abort_done = false;
    thvd1450_transport_enter(h, THVD1450_TRANSPORT_STATE_ABORTING);
}

/* Commit cleanup independently of the primary TX outcome. */
static void thvd1450_transport_end_cleanup(thvd1450_transport_handle_t *h, bool success)
{
    const bool recovery = h->snapshot.state == THVD1450_TRANSPORT_STATE_RECOVERING;
    h->snapshot.cleanup_failed = !success;
    h->snapshot.rx_ready = success;
    thvd1450_transport_enter(h, success ? THVD1450_TRANSPORT_STATE_RX_IDLE :
        THVD1450_TRANSPORT_STATE_FAULT);
    thvd1450_transport_publish(h, recovery ? THVD1450_TRANSPORT_EVENT_RECOVERY_RESULT :
        THVD1450_TRANSPORT_EVENT_TX_RESULT, recovery ?
        (success ? THVD1450_TRANSPORT_RESULT_SUCCESS : THVD1450_TRANSPORT_RESULT_ERROR) :
        h->pending_result);
}

/* An initialization/idle failure cannot overwrite an unread terminal record. */
static void thvd1450_transport_fault(thvd1450_transport_handle_t *h)
{
    h->snapshot.rx_ready = false;
    h->snapshot.cleanup_failed = true;
    thvd1450_transport_enter(h, THVD1450_TRANSPORT_STATE_FAULT);
    if (!h->terminal_pending) {
        thvd1450_transport_publish(h, THVD1450_TRANSPORT_EVENT_FAULT,
            THVD1450_TRANSPORT_RESULT_ERROR);
    } else {
        h->fault_pending = true;
    }
}

/* Interpret retryable UART outcomes without assuming an unknown status is success. */
static bool thvd1450_transport_retry(thvd1450_uart_status_t status)
{
    return status == THVD1450_UART_PENDING || status == THVD1450_UART_BUSY;
}

/* Validate all mandatory callbacks and the optional reader's capacity contract. */
static bool thvd1450_transport_valid_uart(const thvd1450_uart_port_t *p)
{
    return p != NULL && p->max_tx_length != 0U &&
        (p->backend == THVD1450_UART_INTERRUPT || p->backend == THVD1450_UART_DMA ||
        p->backend == THVD1450_UART_POLLING) &&
        p->ops.prepare_tx != NULL && p->ops.start_tx != NULL &&
        p->ops.take_events != NULL && p->ops.has_events != NULL &&
        p->ops.request_abort != NULL && p->ops.query_quiescent != NULL &&
        p->ops.configure_rx != NULL && ((p->ops.read_rx != NULL) == (p->max_rx_read != 0U));
}

/* Validate the explicit electrical TX mode against the board profile. */
static bool thvd1450_transport_valid_mode(thvd1450_control_t control, thvd1450_mode_t mode)
{
    return (mode == THVD1450_MODE_TX && control != THVD1450_CTRL_DE_ONLY) ||
        (mode == THVD1450_MODE_TX_ECHO && control != THVD1450_CTRL_TIED);
}

/* Compute minimum physical hold without overflow or downward rounding. */
static bool thvd1450_transport_hold(uint32_t us, uint32_t hz, uint32_t *ticks)
{
    const uint64_t p = (uint64_t)us * hz;
    const uint64_t n = p / UINT64_C(1000000) +
        (p % UINT64_C(1000000) != 0U ? 1U : 0U) + 1U;
    if (us < THVD1450_TX_HOLD_MIN_US || n > THVD1450_INTERVAL_MAX_TICKS) {
        return false;
    }
    *ticks = (uint32_t)n;
    return true;
}

/* =========================================================================
 * API 01: thvd1450_transport_init
 * ========================================================================= */
thvd1450_transport_status_t thvd1450_transport_init(
    thvd1450_transport_handle_t *handle,
    const thvd1450_transport_config_t *config,
    const thvd1450_transport_binding_t *binding
)
{
    thvd1450_binding_info_t info;
    thvd1450_snapshot_t core;
    uint32_t hold;
    if (handle == NULL || config == NULL || binding == NULL ||
        binding->core == NULL || binding->clock_port == NULL ||
        !thvd1450_transport_valid_uart(binding->uart)) {
        return THVD1450_TRANSPORT_ERROR_INVALID_ARG;
    }
    if (handle->snapshot.state != THVD1450_TRANSPORT_STATE_UNINITIALIZED) {
        return THVD1450_TRANSPORT_ERROR_INVALID_STATE;
    }
    if (thvd1450_get_binding_info(binding->core, &info) != THVD1450_OK ||
        info.port != binding->clock_port ||
        !thvd1450_transport_hold(config->tx_hold_us, info.port->tick_max_hz, &hold) ||
        config->cleanup_timeout_ticks == 0U ||
        config->cleanup_timeout_ticks > THVD1450_INTERVAL_MAX_TICKS) {
        return THVD1450_TRANSPORT_ERROR_INVALID_ARG;
    }
    if (!thvd1450_transport_valid_mode(info.control, config->tx_mode)) {
        return THVD1450_TRANSPORT_ERROR_UNSUPPORTED;
    }
    (void)thvd1450_get_state(binding->core, &core);
    if (info.event_pending || !core.ready_valid || core.ready_mode != THVD1450_MODE_RX ||
        core.state != THVD1450_STATE_READY || !core.release_confirmed) {
        return THVD1450_TRANSPORT_ERROR_INVALID_STATE;
    }
    *handle = (thvd1450_transport_handle_t){.binding = *binding, .config = *config,
        .hold_ticks = hold, .snapshot.bus_release_confirmed = true};
    handle->cleanup_start_us = thvd1450_transport_now(handle);
    thvd1450_transport_enter(handle, THVD1450_TRANSPORT_STATE_INITIALIZING);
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
    if (handle->snapshot.state == THVD1450_TRANSPORT_STATE_FAULT) {
        return THVD1450_TRANSPORT_ERROR_INVALID_STATE;
    }
    if (handle->snapshot.state != THVD1450_TRANSPORT_STATE_RX_IDLE ||
        handle->terminal_pending) {
        return THVD1450_TRANSPORT_ERROR_BUSY;
    }
    uint32_t id = handle->snapshot.operation_id + 1U;
    if (id == 0U) {
        id = 1U;
    }
    handle->tx = (thvd1450_uart_tx_t){request->data, request->length, id};
    handle->snapshot.operation_id = id;
    handle->snapshot.tx_buffer_owned = true;
    handle->snapshot.rx_ready = false;
    handle->transaction_timeout_ticks = request->timeout_ticks;
    handle->transaction_start_us = thvd1450_transport_now(handle);
    handle->abort_requested = false;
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
    if (!thvd1450_transport_active(handle)) {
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
    if (handle->snapshot.state != THVD1450_TRANSPORT_STATE_FAULT) {
        return THVD1450_TRANSPORT_ERROR_INVALID_STATE;
    }
    if (handle->terminal_pending || handle->fault_pending) {
        return THVD1450_TRANSPORT_ERROR_BUSY;
    }
    handle->cleanup_start_us = thvd1450_transport_now(handle);
    handle->release_started = false;
    handle->uart_abort_done = false;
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
        if (handle->fault_pending) {
            handle->fault_pending = false;
            thvd1450_transport_publish(handle, THVD1450_TRANSPORT_EVENT_FAULT,
                THVD1450_TRANSPORT_RESULT_ERROR);
        }
        return THVD1450_TRANSPORT_OK;
    }
    if (handle->rx_flags != 0U) {
        *event = (thvd1450_transport_event_t){.type = THVD1450_TRANSPORT_EVENT_RX_ACTIVITY,
            .timestamp_us = thvd1450_transport_now(handle), .rx_flags = handle->rx_flags};
        handle->rx_flags = 0U;
        return THVD1450_TRANSPORT_OK;
    }
    return THVD1450_TRANSPORT_ERROR_NO_DATA;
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
    if (handle == NULL || data == NULL || capacity == 0U || count == NULL) {
        return THVD1450_TRANSPORT_ERROR_INVALID_ARG;
    }
    if (handle->snapshot.state == THVD1450_TRANSPORT_STATE_UNINITIALIZED) {
        return THVD1450_TRANSPORT_ERROR_NOT_INITIALIZED;
    }
    const thvd1450_uart_port_t *p = handle->binding.uart;
    if (p->ops.read_rx == NULL) {
        return THVD1450_TRANSPORT_ERROR_UNSUPPORTED;
    }
    if (capacity > p->max_rx_read) {
        return THVD1450_TRANSPORT_ERROR_INVALID_ARG;
    }
    size_t n = 0U;
    if (p->ops.read_rx(p->context, data, capacity, &n) != THVD1450_UART_OK || n > capacity) {
        return THVD1450_TRANSPORT_ERROR_PORT;
    }
    *count = n;
    return THVD1450_TRANSPORT_OK;
}

/* =========================================================================
 * API 08: thvd1450_transport_has_pending
 * ========================================================================= */
bool thvd1450_transport_has_pending(const thvd1450_transport_handle_t *handle)
{
    if (handle == NULL || handle->snapshot.state == THVD1450_TRANSPORT_STATE_UNINITIALIZED) {
        return false;
    }
    const thvd1450_uart_port_t *p = handle->binding.uart;
    return handle->terminal_pending || handle->rx_flags != 0U || handle->abort_requested ||
        p->ops.has_events(p->context) || thvd1450_has_pending(handle->binding.core) ||
        thvd1450_transport_active(handle) || thvd1450_transport_cleaning(handle) ||
        handle->snapshot.state == THVD1450_TRANSPORT_STATE_INITIALIZING;
}

/* =========================================================================
 * API 09: thvd1450_transport_next_deadline
 * ========================================================================= */

/* Select the smaller relative interval rather than comparing absolute wrapped times. */
static void thvd1450_transport_min(uint32_t value, uint32_t *best)
{
    if (value < *best) {
        *best = value;
    }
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
    uint32_t best = UINT32_MAX;
    uint32_t core_deadline;
    if (thvd1450_transport_active(handle)) {
        best = thvd1450_transport_remaining(now, handle->transaction_start_us,
            handle->transaction_timeout_ticks);
    }
    if (thvd1450_transport_cleaning(handle) ||
        handle->snapshot.state == THVD1450_TRANSPORT_STATE_INITIALIZING) {
        best = thvd1450_transport_remaining(now, handle->cleanup_start_us,
            handle->config.cleanup_timeout_ticks);
    }
    if (handle->snapshot.state == THVD1450_TRANSPORT_STATE_TX_HOLD_WAIT) {
        thvd1450_transport_min(thvd1450_transport_remaining(now, handle->hold_start_us,
            handle->hold_ticks), &best);
    }
    if (thvd1450_next_deadline(handle->binding.core, &core_deadline) == THVD1450_OK) {
        const uint32_t delta = core_deadline - now;
        thvd1450_transport_min(delta > THVD1450_INTERVAL_MAX_TICKS ? 0U : delta, &best);
    }
    if (best == UINT32_MAX) {
        return THVD1450_TRANSPORT_ERROR_NO_DATA;
    }
    *deadline_us = now + best;
    return THVD1450_TRANSPORT_OK;
}

/* =========================================================================
 * API 10: thvd1450_transport_process
 * ========================================================================= */

/* Check independent buffer quiescence; never infer it from TC or abort return. */
static thvd1450_uart_status_t thvd1450_transport_quiescent(thvd1450_transport_handle_t *h)
{
    const thvd1450_uart_port_t *p = h->binding.uart;
    bool quiet = false;
    const thvd1450_uart_status_t s = p->ops.query_quiescent(p->context,
        h->snapshot.operation_id, &quiet);
    if (s != THVD1450_UART_OK) {
        return THVD1450_UART_ERROR;
    }
    if (!quiet) {
        return THVD1450_UART_PENDING;
    }
    h->snapshot.tx_buffer_owned = false;
    return THVD1450_UART_OK;
}

/* Initiate release before any normal core work, including pending TX assertions. */
static void thvd1450_transport_release(thvd1450_transport_handle_t *h)
{
    thvd1450_snapshot_t s = thvd1450_transport_core_state(h);
    thvd1450_transport_drain_core(h);
    if (s.state == THVD1450_STATE_FAULT) {
        thvd1450_process(h->binding.core);
        thvd1450_transport_drain_core(h);
        const thvd1450_status_t r = thvd1450_recover(h->binding.core);
        h->release_started = r == THVD1450_OK;
    } else {
        h->release_started = thvd1450_abort_to_rx(h->binding.core) == THVD1450_OK;
    }
    (void)thvd1450_transport_core_state(h);
}

/* Bounded cleanup; attempt UART stop and bus release independently. */
static void thvd1450_transport_cleanup(thvd1450_transport_handle_t *h)
{
    const thvd1450_uart_port_t *p = h->binding.uart;
    if (!h->release_started) {
        thvd1450_transport_release(h);
    } else {
        const thvd1450_snapshot_t s = thvd1450_transport_service_core(h);
        if (s.state == THVD1450_STATE_FAULT) {
            h->release_started = false;
        }
    }
    if (!h->uart_abort_done) {
        h->uart_abort_done = p->ops.request_abort(p->context,
            h->snapshot.operation_id) == THVD1450_UART_OK;
    }
    const bool quiet = thvd1450_transport_quiescent(h) == THVD1450_UART_OK;
    const thvd1450_snapshot_t s = thvd1450_transport_core_state(h);
    if (thvd1450_transport_remaining(thvd1450_transport_now(h), h->cleanup_start_us,
        h->config.cleanup_timeout_ticks) == 0U) {
        thvd1450_transport_end_cleanup(h, false);
        return;
    }
    if (quiet && h->uart_abort_done && s.ready_valid && s.ready_mode == THVD1450_MODE_RX &&
        s.release_confirmed) {
        const thvd1450_uart_status_t r = p->ops.configure_rx(p->context, THVD1450_UART_RX_REMOTE);
        if (r == THVD1450_UART_OK && thvd1450_transport_remaining(thvd1450_transport_now(h),
            h->cleanup_start_us, h->config.cleanup_timeout_ticks) != 0U) {
            thvd1450_transport_end_cleanup(h, true);
        }
    }
}

/* Suppress local echo, prepare UART, then request the configured TX mode. */
static bool thvd1450_transport_prepare(thvd1450_transport_handle_t *h)
{
    const thvd1450_uart_port_t *p = h->binding.uart;
    if (h->phase == PHASE_FIRST) {
        const thvd1450_uart_status_t s = p->ops.configure_rx(p->context,
            THVD1450_UART_RX_SUPPRESS);
        if (s == THVD1450_UART_OK) {
            h->phase = PHASE_SECOND;
        }
        return s == THVD1450_UART_OK || thvd1450_transport_retry(s);
    }
    const thvd1450_uart_status_t s = p->ops.prepare_tx(p->context, h->snapshot.operation_id);
    if (thvd1450_transport_retry(s)) {
        return true;
    }
    if (s != THVD1450_UART_OK ||
        thvd1450_request_mode(h->binding.core, h->config.tx_mode) != THVD1450_OK) {
        return false;
    }
    thvd1450_transport_enter(h, THVD1450_TRANSPORT_STATE_TX_ENABLE_WAIT);
    return true;
}

/* Start the backend only once after transceiver readiness. */
static bool thvd1450_transport_start(thvd1450_transport_handle_t *h)
{
    const thvd1450_uart_port_t *p = h->binding.uart;
    const thvd1450_snapshot_t s = thvd1450_transport_service_core(h);
    if (s.state == THVD1450_STATE_FAULT) {
        return false;
    }
    if (!s.ready_valid || s.ready_mode != h->config.tx_mode) {
        return true;
    }
    const thvd1450_uart_status_t r = p->ops.start_tx(p->context, &h->tx);
    if (r == THVD1450_UART_BUSY) {
        return true;
    }
    if (r != THVD1450_UART_OK) {
        return false;
    }
    thvd1450_transport_enter(h, THVD1450_TRANSPORT_STATE_TX_ACTIVE);
    return true;
}

/* Wait for both final stop bit hold and positive buffer-quiescence evidence. */
static bool thvd1450_transport_hold_step(thvd1450_transport_handle_t *h)
{
    const thvd1450_uart_status_t s = thvd1450_transport_quiescent(h);
    if (s == THVD1450_UART_ERROR) {
        return false;
    }
    if (s != THVD1450_UART_OK || thvd1450_transport_remaining(thvd1450_transport_now(h),
        h->hold_start_us, h->hold_ticks) != 0U) {
        return true;
    }
    if (thvd1450_request_mode(h->binding.core, THVD1450_MODE_RX) != THVD1450_OK) {
        return false;
    }
    thvd1450_transport_enter(h, THVD1450_TRANSPORT_STATE_RX_RECOVERY);
    return true;
}

/* Open the receive window only after physical readiness and normal release. */
static bool thvd1450_transport_finish_tx(thvd1450_transport_handle_t *h)
{
    const thvd1450_uart_port_t *p = h->binding.uart;
    const thvd1450_snapshot_t s = thvd1450_transport_service_core(h);
    if (s.state == THVD1450_STATE_FAULT) {
        return false;
    }
    if (!s.ready_valid || s.ready_mode != THVD1450_MODE_RX || !s.release_confirmed) {
        return true;
    }
    const thvd1450_uart_status_t r = p->ops.configure_rx(p->context, THVD1450_UART_RX_REMOTE);
    if (thvd1450_transport_retry(r)) {
        return true;
    }
    if (r != THVD1450_UART_OK) {
        return false;
    }
    if (thvd1450_transport_remaining(thvd1450_transport_now(h), h->transaction_start_us,
        h->transaction_timeout_ticks) == 0U) {
        return true;
    }
    h->snapshot.rx_ready = true;
    thvd1450_transport_enter(h, THVD1450_TRANSPORT_STATE_RX_IDLE);
    thvd1450_transport_publish(h, THVD1450_TRANSPORT_EVENT_TX_RESULT,
        THVD1450_TRANSPORT_RESULT_SUCCESS);
    return true;
}

/* Initial RX setup is bounded by the cleanup budget. */
static void thvd1450_transport_initialize(thvd1450_transport_handle_t *h)
{
    const thvd1450_uart_port_t *p = h->binding.uart;
    if (thvd1450_transport_remaining(thvd1450_transport_now(h), h->cleanup_start_us,
        h->config.cleanup_timeout_ticks) == 0U) {
        thvd1450_transport_fault(h);
        return;
    }
    const thvd1450_uart_status_t r = p->ops.configure_rx(p->context, THVD1450_UART_RX_REMOTE);
    if (r == THVD1450_UART_OK && thvd1450_transport_remaining(thvd1450_transport_now(h),
        h->cleanup_start_us, h->config.cleanup_timeout_ticks) != 0U) {
        h->snapshot.rx_ready = true;
        thvd1450_transport_enter(h, THVD1450_TRANSPORT_STATE_RX_IDLE);
        thvd1450_transport_publish(h, THVD1450_TRANSPORT_EVENT_RX_READY,
            THVD1450_TRANSPORT_RESULT_SUCCESS);
    } else if (!thvd1450_transport_retry(r)) {
        thvd1450_transport_fault(h);
    }
}

/* Execute at most one normal phase; final TC is accepted only after start. */
static bool thvd1450_transport_step(thvd1450_transport_handle_t *h, uint32_t flags)
{
    switch (h->snapshot.state) {
    case THVD1450_TRANSPORT_STATE_TX_PREPARE:
        return thvd1450_transport_prepare(h);
    case THVD1450_TRANSPORT_STATE_TX_ENABLE_WAIT:
        return thvd1450_transport_start(h);
    case THVD1450_TRANSPORT_STATE_TX_ACTIVE:
        if ((flags & THVD1450_UART_TX_WIRE_DONE) != 0U) {
            h->hold_start_us = thvd1450_transport_now(h);
            thvd1450_transport_enter(h, THVD1450_TRANSPORT_STATE_TX_HOLD_WAIT);
        }
        return true;
    case THVD1450_TRANSPORT_STATE_TX_HOLD_WAIT:
        return thvd1450_transport_hold_step(h);
    case THVD1450_TRANSPORT_STATE_RX_RECOVERY:
        return thvd1450_transport_finish_tx(h);
    default:
        return false;
    }
}

/* Resolve competing observations before executing any normal state transition. */
static void thvd1450_transport_run_tx(
    thvd1450_transport_handle_t *h,
    bool event_ok,
    uint32_t flags
)
{
    if (h->abort_requested) {
        thvd1450_transport_begin_cleanup(h, THVD1450_TRANSPORT_RESULT_ABORTED);
    } else if (!event_ok || (flags & THVD1450_UART_TX_ERROR) != 0U) {
        thvd1450_transport_begin_cleanup(h, THVD1450_TRANSPORT_RESULT_ERROR);
    } else if (thvd1450_transport_remaining(thvd1450_transport_now(h), h->transaction_start_us,
        h->transaction_timeout_ticks) == 0U) {
        thvd1450_transport_begin_cleanup(h, THVD1450_TRANSPORT_RESULT_TIMEOUT);
    } else if (!thvd1450_transport_step(h, flags)) {
        thvd1450_transport_begin_cleanup(h, THVD1450_TRANSPORT_RESULT_ERROR);
    }
    if (thvd1450_transport_cleaning(h)) {
        thvd1450_transport_cleanup(h);
    }
}

void thvd1450_transport_process(thvd1450_transport_handle_t *handle)
{
    if (handle == NULL || handle->snapshot.state == THVD1450_TRANSPORT_STATE_UNINITIALIZED ||
        handle->snapshot.state == THVD1450_TRANSPORT_STATE_FAULT) {
        return;
    }
    const thvd1450_uart_port_t *p = handle->binding.uart;
    thvd1450_uart_events_t e = {0};
    const bool ok = p->ops.take_events(p->context, &e) == THVD1450_UART_OK;
    if (ok) {
        handle->rx_flags |= e.rx_flags;
    }
    const uint32_t flags = ok && e.tx_id == handle->snapshot.operation_id ? e.tx_flags : 0U;
    if (thvd1450_transport_active(handle)) {
        thvd1450_transport_run_tx(handle, ok, flags);
    } else if (thvd1450_transport_cleaning(handle)) {
        thvd1450_transport_cleanup(handle);
    } else if (!ok) {
        thvd1450_transport_fault(handle);
    } else if (handle->snapshot.state == THVD1450_TRANSPORT_STATE_INITIALIZING) {
        thvd1450_transport_initialize(handle);
    }
}
